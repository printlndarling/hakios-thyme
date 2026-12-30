/*
 * The cameras' frames made into pictures by the processor (see camera_isp.h): one pixel per 2x2
 * cell, the nearest cell for each pixel of the picture (previews), or every pixel by bilinear
 * demosaic (stills); per pixel, in this order: the black level off, lens shading (a grid of gains per
 * colour, when there is one), the white balance's and AE's gains, the colour matrix (identity until
 * one is set), sRGB's curve. Grey-world white balance; no noise reduction yet. The colour matrix and
 * the lens shading can come from the camera's own tuning (isp_load_tuning(), isp_tune()).
 */
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "camera_isp.h"

#define WHITE           959             /* 1023 less the black level of 64 */
#define LUT_WHITE       3836            /* WHITE in the gamma table's steps */

void
isp_init(struct isp *isp)
{
	memset(isp, 0, sizeof(*isp));
	isp->wb[0] = isp->wb[1] = isp->wb[2] = 1;
	isp->wb_state[0] = isp->wb_state[1] = 1.6f;
	isp->wb_bias[0] = isp->wb_bias[1] = 1;
	isp->sat = 1;
	isp->digital = 1;
	isp->zoom = 1;
	for (int i = 0; i < 3; i++) {
		isp->ccm[i][i] = 1;
	}
	for (int i = 0; i < 4096; i++) {
		double v = i >= LUT_WHITE ? 1 : (double)i / LUT_WHITE;
		/* Shadow pedestal toe cuts optical flare/residual black lift that turns blacks grey. */
		const double toe = 0.012;
		v = v <= toe ? 0.0 : (v - toe) / (1.0 - toe);
		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		/* Gentle monotonic S-curve contrast matching phone ISP tone mapping. */
		v = v + 0.16 * v * (1.0 - v) * (2.0 * v - 1.0);
		v = v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
		isp->gamma[i] = (uint8_t)(v * 255 + 0.5);
	}
}

/* where red and blue are in a cell (0 top left, 1 top right, 2 bottom left, 3 bottom right) */
static void
cell_places(uint32_t bayer, int *r, int *b)
{
	static const int red[4] = { 0, 1, 2, 3 }, blue[4] = { 3, 2, 1, 0 };

	*r = red[bayer & 3];
	*b = blue[bayer & 3];
}

/* the four values of the cell at cx of the pair of lines from `top' (above black, 0 and up) */
static inline void
cell(const uint8_t *top, size_t stride, uint32_t cx, int v[4])
{
	const uint8_t *g0 = top + (size_t)(cx >> 1) * 5, *g1 = g0 + stride;
	unsigned o = (cx & 1) * 2;

	v[0] = (g0[o] << 2 | (g0[4] >> (o * 2) & 3)) - 64;
	v[1] = (g0[o + 1] << 2 | (g0[4] >> (o * 2 + 2) & 3)) - 64;
	v[2] = (g1[o] << 2 | (g1[4] >> (o * 2) & 3)) - 64;
	v[3] = (g1[o + 1] << 2 | (g1[4] >> (o * 2 + 2) & 3)) - 64;
	for (int i = 0; i < 4; i++) {
		v[i] = v[i] < 0 ? 0 : v[i];
	}
}

float
isp_sharpness(const struct hakios_camera_frame *f, const uint8_t *raw, float x0, float y0, float x1, float y1, float *level)
{
	enum { MAX_BLOCKS = 256 };
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	uint32_t cx0 = (uint32_t)(x0 * cells_w), cx1 = (uint32_t)(x1 * cells_w), cy0 = (uint32_t)(y0 * cells_h),
	    cy1 = (uint32_t)(y1 * cells_h);
	/*
	 * Adaptive block size: 1x1 Bayer cell (2x2 pixels) in normal light preserves fine high-frequency
	 * edges so AF finds a sharp, unambiguous peak; 2x2 or 4x4 cells in high-ISO dark scenes suppresses
	 * sensor read noise so dark frames do not chase noise peaks.
	 */
	uint32_t unity = f->gain_unity ? f->gain_unity : 32;
	uint32_t block = f->gain >= 24 * unity ? 4 : f->gain >= 12 * unity ? 2 : 1;
	uint32_t step = block;
	float above[MAX_BLOCKS], here[MAX_BLOCKS];
	double steps = 0, sum = 0;
	uint32_t blocks_w, rows = 0, n = 0;
	int r, b;

	cell_places(f->bayer, &r, &b);
	cx1 = cx1 > cells_w ? cells_w : cx1;
	cy1 = cy1 > cells_h ? cells_h : cy1;
	if (cx1 <= cx0 + block || cy1 <= cy0 + block) {
		if (level != NULL) {
			*level = 0;
		}
		return 0;
	}
	while ((cx1 - cx0) / step > MAX_BLOCKS || (cy1 - cy0) / step > MAX_BLOCKS) {
		step += block;
	}
	blocks_w = (cx1 - cx0) / step;
	if (blocks_w > MAX_BLOCKS) {
		blocks_w = MAX_BLOCKS;
	}
	float inv = 1.0f / (2.0f * (float)(block * block));

	for (uint32_t by = cy0; by + block <= cy1; by += step, rows++) {
		for (uint32_t bx = 0; bx < blocks_w; bx++) {
			uint32_t g = 0;
			uint32_t bx0 = cx0 + bx * step;

			for (uint32_t cy = by; cy < by + block; cy++) {
				const uint8_t *top = raw + (size_t)cy * 2 * f->stride;

				for (uint32_t cx = bx0; cx < bx0 + block; cx++) {
					int v[4];

					cell(top, f->stride, cx, v);
					for (int i = 0; i < 4; i++) {
						g += i != r && i != b ? (uint32_t)v[i] : 0;
					}
				}
			}
			here[bx] = (float)g * inv;
			sum += here[bx];
			n++;
			if (bx > 0) {
				float dx = here[bx] - here[bx - 1];

				steps += (double)dx * dx;
			}
			if (rows > 0) {
				float dy = here[bx] - above[bx];

				steps += (double)dy * dy;
			}
		}
		memcpy(above, here, sizeof(float) * blocks_w);
	}
	double mean = n ? sum / n : 0;

	if (level != NULL) {
		*level = (float)mean;
	}
	return mean > 0 ? (float)(steps / n / (mean * mean)) : 0;
}

static inline void lsc_at(const struct isp *isp, float u, float v, float g[3]);

void
isp_measure(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, struct isp_stats *s)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	double sum[3] = { 0, 0, 0 }, grey[2] = { 0, 0 }, neutral[2] = { 0, 0 };
	float gains[3] = { 1, 1, 1 };
	int r, b;

	memset(s, 0, sizeof(*s));
	cell_places(f->bayer, &r, &b);
	for (uint32_t cy = 0; cy < cells_h; cy += 4) {
		const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
		float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0;

		for (uint32_t cx = 0; cx < cells_w; cx += 4) {
			int v[4], g = 0, top_v = 0;

			cell(top, f->stride, cx, v);
			for (int i = 0; i < 4; i++) {
				g += i != r && i != b ? v[i] : 0;
				top_v = v[i] > top_v ? v[i] : top_v;
			}
			g /= 2;
			sum[0] += v[r];
			sum[1] += g;
			sum[2] += v[b];
			/*
			 * The white balance leaves out a cell with a colour near white -- a lamp, a screen:
			 * green, the most sensitive, stops there first and the cell would count as magenta --
			 * and one near black, where noise cut off at the black level is all there is.
			 */
			if (top_v < WHITE * 9 / 10 && g >= 24) {
				float cr = (float)v[r], cg = (float)g, cb = (float)v[b];

				/*
				 * As the picture will have it: the lens shading raises the corners several times, and
				 * the light there counts for that much more than in the frame as it comes.
				 */
				if (isp != NULL && isp->lsc.on) {
					lsc_at(isp, cells_w > 1 ? (float)cx / (cells_w - 1) : 0, v_pos, gains);
					cr *= gains[0];
					cg *= gains[1];
					cb *= gains[2];
				}
				/*
				 * The white patch's histogram: the cell's colour, R/G across and B/G up, each
				 * weighted by its green. A room's white furniture and lit walls land together in
				 * one bin; a coloured wall the size of a room in another.
				 */
				{
					float u = cr / cg, v = cb / cg;
					int bu = (int)((u - 0.5f) * 16.0f), bv = (int)((v - 0.5f) * 16.0f);

					if (bu >= 0 && bu < 16 && bv >= 0 && bv < 16) {
						s->chroma[bu][bv] += cg;
					}
				}
				/*
				 * Each cell's colour, not its light: summed, a lamp or a screen in the picture -- tens of
				 * times brighter than the room it is in -- would have the white balance to itself, and
				 * the room would be left the colour of its light.
				 */
				grey[0] += cr / cg;
				grey[1] += cb / cg;
				s->grey_cells++;
				/*
				 * Grey, or within a third of it in red and blue, with the white balance as it is: what
				 * the white balance should make grey, without the coloured things around it (the
				 * colour matrix makes any mistake in it twice as plain).
				 */
				if (isp != NULL) {
					float wr = cr * isp->wb[0] / cg, wb = cb * isp->wb[2] / cg;

					if (wr > 0.75f && wr < 1.33f && wb > 0.75f && wb < 1.33f) {
						neutral[0] += cr / cg;
						neutral[1] += cb / cg;
						s->neutral_cells++;
					}
				}
			}
			s->hist[g >> 4 > 63 ? 63 : g >> 4]++;
			s->cells++;
		}
	}
	for (int c = 0; c < 3; c++) {
		s->mean[c] = s->cells ? sum[c] / s->cells : 0;
	}
	for (int c = 0; c < 2; c++) {
		s->grey[c] = s->grey_cells ? grey[c] / s->grey_cells : 0;
		s->neutral[c] = s->neutral_cells ? neutral[c] / s->neutral_cells : 0;
	}
	/*
	 * The white patch: the histogram's brightest bin that is near grey, its 3 x 3 neighbourhood
	 * taken as one, and a mild preference for the warm side -- this sensor's whites are red over
	 * blue under every light from a candle up, so a colour on the other side of grey is a
	 * painted wall or a coloured object, not the light.
	 */
	{
		double best = 0, total = 0;
		int best_x = -1, best_y = -1;

		for (int y = 0; y < 16; y++) {
			for (int x = 0; x < 16; x++) {
				double w = s->chroma[x][y];
				float u = 0.5f + (x + 0.5f) / 16.0f, v = 0.5f + (y + 0.5f) / 16.0f;
				float off = fabsf(u - 1) + fabsf(v - 1);
				float warm = (u + 0.2f) / (v + 0.2f);

				total += w;
				if (w <= 0) {
					continue;
				}
				warm = warm < 0.3f ? 0.3f : warm > 3 ? 3 : warm;
				if (w / (off + 0.08) * warm > best) {
					best = w / (off + 0.08) * warm;
					best_x = x;
					best_y = y;
				}
			}
		}
		s->cluster_valid = 0;
		if (best_x >= 0) {
			int x0 = best_x > 0 ? best_x - 1 : 0, x1 = best_x < 15 ? best_x + 1 : 15;
			int y0 = best_y > 0 ? best_y - 1 : 0, y1 = best_y < 15 ? best_y + 1 : 15;
			double sum = 0, su = 0, sv = 0;

			for (int y = y0; y <= y1; y++) {
				for (int x = x0; x <= x1; x++) {
					double w = s->chroma[x][y];

					su += (0.5 + (x + 0.5) / 16.0) * w;
					sv += (0.5 + (y + 0.5) / 16.0) * w;
					sum += w;
				}
			}
			if (sum > total * 0.002) {
				s->cluster[0] = su / sum;
				s->cluster[1] = sv / sum;
				s->cluster_valid = 1;
			}
		}
	}
	for (int i = 63, above = 0; i >= 0; i--) {
		above += s->hist[i];
		if (above * 100 >= (int)s->cells) {
			s->bright = i * 16 + 8;
			break;
		}
	}
}

/*
 * Green's mean towards 15 % of white, unless that would put 1 % of the picture into white. The
 * exposure, longest first: the frame's lines at the shortest frame, then gain to 16x, then frames up
 * to max_frame_lines, then gain to the most; beyond that, digital gain (up to 4x).
 */
bool
isp_ae(struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *s, struct hakios_camera_command *c)
{
	double now = (double)f->exposure_lines * f->gain / f->gain_unity * isp->digital, ratio, want;
	double target = 0.13 * WHITE;
	/*
	 * The mean is smoothed: a panning preview's moves from a bright wall to a dark fridge
	 * and back within a frame or two, and an exposure that chased each frame flashed the
	 * picture bright and dark as the phone turned (0.12 a frame is a third of a second).
	 */
	double measured = s->mean[1] * isp->digital > 0.5 ? s->mean[1] * isp->digital : 0.5;

	bool startup = isp->ae_frames < 15;

	if (isp->ae_frames == 0) {
		isp->ae_mean = (float)measured;
	} else if (startup) {
		isp->ae_mean = isp->ae_mean * 0.50f + (float)measured * 0.50f;
	} else {
		isp->ae_mean = isp->ae_mean * 0.88f + (float)measured * 0.12f;
	}
	isp->ae_frames++;
	double mean = isp->ae_mean;
	/*
	 * Once settled, ignore violent shakes that change light faster than smoothing; during
	 * initial startup/switch convergence, adjust immediately so white-out clears in < 0.5 s.
	 */
	if (!startup && measured <= 0.55 * WHITE && isp->ae_prev_mean > 1 && fabsf((float)mean - isp->ae_prev_mean) > 0.15f * isp->ae_prev_mean) {
		isp->ae_prev_mean = (float)mean;
		return false;
	}
	isp->ae_prev_mean = (float)mean;
	double bright = s->bright * isp->digital;
	uint32_t fast = f->frame_lines_min - f->margin, longest = isp->max_frame_lines ? isp->max_frame_lines : 2 * f->frame_lines_min;
	if (f->frame_lines_max >= f->frame_lines_min && longest > f->frame_lines_max) {
		longest = f->frame_lines_max;
	}
	uint32_t lines, gain, frame_lines = 0;
	double digital = 1;

	if (isp->asked && (f->exposure_lines != isp->asked_lines || f->gain != isp->asked_gain)) {
		if (++isp->asked_wait < 6) {
			return false;           /* (the last change not in the frames yet) */
		}
		isp->asked = false;
	}
	isp->asked_wait = 0;
	if (isp->ae_hold > 0) {
		isp->ae_hold--;                 /* (the front's change stops and starts the sensor: let the frames come first) */
		return false;
	}
	/* (the measured levels are the sensor's: digital gain is applied to the picture only) */
	ratio = target / mean;
	if (bright * ratio > 0.9 * WHITE && bright > 0) {
		ratio = 0.9 * WHITE / bright > target / mean * 0.5 ? 0.9 * WHITE / bright : target / mean * 0.5;
	}
	ratio = ratio < 0.25 ? 0.25 : ratio > 4 ? 4 : ratio;
	/* (a tenth either way is under the noise of a dark frame's mean; the front's
	 * exposure costs a stop and a start, so chasing a few per cent costs frames) */
	if (ratio > 0.90 && ratio < 1.10) {
		return false;
	}
	/*
	 * A little under halfway (in logarithms) to the exposure the frame asks for. The
	 * full step rang: a frame's exposure reaches this measurement one frame after the
	 * header names it, and a step of 0.7 against that delay gives a second-order loop
	 * whose ringing took fifteen frames to die -- the preview's bright and dark
	 * flicker. 0.4 damps it in four or five.
	 */
	want = now * pow(ratio, startup ? 0.65 : 0.4);
	double hi = startup ? 2.2 : 1.22, lo = startup ? 0.45 : 0.82;

	if (want > now * hi) {
		want = now * hi;
	}
	if (want < now * lo) {
		want = now * lo;
	}
	if (want <= fast) {
		lines = want < 4 ? 4 : (uint32_t)want;
		gain = f->gain_unity;
		/* (the frame is as short as the shortest the sensor offers: its length
		 * is the frame time, and so the frame rate, as well as a ceiling) */
		frame_lines = f->frame_lines_min;
	} else if (want <= (double)fast * 16) {
		lines = fast;
		gain = (uint32_t)(want / fast * f->gain_unity);
		frame_lines = f->frame_lines_min;
	} else {
		lines = (uint32_t)(want / 16);
		lines = lines > longest - f->margin ? longest - f->margin : lines < fast ? fast : lines;
		frame_lines = lines + f->margin;
		double g = want / lines;

		if (g > (double)f->gain_max / f->gain_unity) {
			digital = g / ((double)f->gain_max / f->gain_unity);
			digital = digital > 4 ? 4 : digital;
			g = (double)f->gain_max / f->gain_unity;
		}
		gain = (uint32_t)(g * f->gain_unity);
	}
	isp->digital = (float)digital;
	isp->asked_lines = lines;
	isp->asked_gain = gain;
	isp->asked_frame_lines = frame_lines;
	isp->asked = true;
	isp->asked_wait = 0;
	isp->ae_hold = startup ? 2 : (isp->ae_hold_frames ? isp->ae_hold_frames : 4);
	memset(c, 0, sizeof(*c));
	c->command = HAKIOS_CAMERA_EXPOSURE;
	c->a = lines;
	c->b = gain;
	c->c = frame_lines;
	return true;
}

/*
 * The point of the reference lights' line nearest a light seen as red over green rg and blue over
 * green bg, on their logarithms: where along it (segment i and how far into it, 0 to 1).
 */
static void
on_reference_line(const struct isp_tuning *t, float rg, float bg, uint32_t *segment, float *along)
{
	float x = logf(rg), y = logf(bg), best = INFINITY;

	*segment = 0;
	*along = 0;
	for (uint32_t i = 0; i + 1 < t->refs; i++) {
		float x0 = logf(t->ref[i][0]), y0 = logf(t->ref[i][1]), dx = logf(t->ref[i + 1][0]) - x0,
		    dy = logf(t->ref[i + 1][1]) - y0, length = dx * dx + dy * dy;
		float u = length > 0 ? ((x - x0) * dx + (y - y0) * dy) / length : 0, d;

		u = u < 0 ? 0 : u > 1 ? 1 : u;
		d = (x0 + u * dx - x) * (x0 + u * dx - x) + (y0 + u * dy - y) * (y0 + u * dy - y);
		if (d < best) {
			best = d;
			*segment = i;
			*along = u;
		}
	}
}

float
isp_cct(const struct isp *isp)
{
	const struct isp_tuning *t = isp->tuning;
	uint32_t i;
	float u;

	if (t == NULL || t->refs < 2 || isp->wb[0] <= 0 || isp->wb[2] <= 0) {
		return 0;
	}
	on_reference_line(t, 1 / isp->wb[0], 1 / isp->wb[2], &i, &u);
	return t->ref[i][2] + u * (t->ref[i + 1][2] - t->ref[i][2]);
}

void
isp_awb(struct isp *isp, const struct isp_stats *s)
{
	/*
	 * The nearly grey cells, when there are enough of them (1 in 32); else every cell neither near
	 * white nor near black, when there are enough of those (1 in 16); else every cell's light.
	 */
	float r, b;

	if (s->neutral_cells * 32 >= s->cells && s->neutral[0] > 0.01 && s->neutral[1] > 0.01) {
		r = (float)(1 / s->neutral[0]);
		b = (float)(1 / s->neutral[1]);
		/*
		 * The neutral cells refine the scene's average, and only so far as they are part of it:
		 * on the grey mat a few bright reflections (2-3 % of the cells) held the white point 20 %
		 * short in red against the camera's other ISP, and the mat came out green.
		 */
		if (s->grey_cells * 16 >= s->cells && s->grey[0] > 0.01 && s->grey[1] > 0.01) {
			float gr = (float)(1 / s->grey[0]), gb = (float)(1 / s->grey[1]);
			float w = (float)s->neutral_cells / (0.25f * (float)s->cells);

			w = w > 1 ? 1 : w;
			r = r * w + gr * (1 - w);
			b = b * w + gb * (1 - w);
		}
	} else if (s->grey_cells * 16 >= s->cells && s->grey[0] > 0.01 && s->grey[1] > 0.01) {
		r = (float)(1 / s->grey[0]);
		b = (float)(1 / s->grey[1]);
	} else if (s->mean[0] >= 2 && s->mean[1] >= 2 && s->mean[2] >= 2) {
		r = (float)(s->mean[1] / s->mean[0]);
		b = (float)(s->mean[1] / s->mean[2]);
	} else {
		return;
	}
	/*
	 * The white patch, when the frame has one: the brightest region near grey is the light a
	 * white surface is under. In a room whose largest coloured surface is a painted wall, the
	 * average is that wall's colour and the whites come out its opposite (a cyan wall made the
	 * fridge pink); the patch is the better witness.
	 */
	if (s->cluster_valid && s->cluster[0] > 0.25 && s->cluster[1] > 0.25) {
		float cr = (float)(1 / s->cluster[0]), cb = (float)(1 / s->cluster[1]);

		r = 0.7f * cr + 0.3f * r;
		b = 0.7f * cb + 0.3f * b;
	}
	/*
	 * Onto the line of the reference lights: a scene's own colours pull grey world off it -- a pink
	 * screen, a green wall -- and off it is what shows as green or magenta, while along it is a
	 * warmer or colder white. (The wide camera under a warm white LED: grey world of the room with a
	 * screen in it 15 % short in both red and blue, the light measured on a white sheet; kept to the
	 * line, 2 % off.)
	 */
	if (isp->tuning != NULL && isp->tuning->refs >= 2) {
		const struct isp_tuning *t = isp->tuning;
		uint32_t i;
		float u;

		on_reference_line(t, 1 / r, 1 / b, &i, &u);
		r = 1 / expf(logf(t->ref[i][0]) + u * (logf(t->ref[i + 1][0]) - logf(t->ref[i][0])));
		b = 1 / expf(logf(t->ref[i][1]) + u * (logf(t->ref[i + 1][1]) - logf(t->ref[i][1])));
	}
	r = r < 0.5f ? 0.5f : r > 4 ? 4 : r;
	b = b < 0.5f ? 0.5f : b > 4 ? 4 : b;
	/* A session's first frames settle quickly (a green cast that lasted
	 * seconds), the rest a little of the way at a time so a passing colour
	 * does not pull the white point.
	 */
	float w = isp->wb_frames == 0 ? 1.0f : isp->wb_frames < 8 ? 0.35f : 0.1f;

	isp->wb_state[0] = isp->wb_state[0] * (1 - w) + r * w;
	isp->wb_state[1] = isp->wb_state[1] * (1 - w) + b * w;
	/* (the camera's own calibration, applied after the smoothing so the scene's
	 * estimate does not carry it into the next frame) */
	isp->wb[0] = isp->wb_state[0] * isp->wb_bias[0];
	isp->wb[2] = isp->wb_state[1] * isp->wb_bias[1];
	if (isp->wb_frames < 1000) {
		isp->wb_frames++;
	}
}

/* the part of the sensor's cells the picture shows: its middle, in the picture's proportions, 1/zoom of it each way */
static void
crop(const struct isp *isp, const struct hakios_camera_frame *f, uint32_t width, uint32_t height, uint32_t *x0, uint32_t *y0,
    uint32_t *cw, uint32_t *ch)
{
	uint32_t w = f->width / 2, h = f->height / 2;
	float zoom = isp->zoom < 1 ? 1 : isp->zoom;

	if ((uint64_t)width * h > (uint64_t)height * w) {
		*cw = w;
		*ch = (uint32_t)((uint64_t)w * height / width);
	} else {
		*ch = h;
		*cw = (uint32_t)((uint64_t)h * width / height);
	}
	*cw = (uint32_t)(*cw / zoom) < 2 ? 2 : (uint32_t)(*cw / zoom);
	*ch = (uint32_t)(*ch / zoom) < 2 ? 2 : (uint32_t)(*ch / zoom);
	*x0 = (w - *cw) / 2;
	*y0 = (h - *ch) / 2;
}

void
isp_set_ccm(struct isp *isp, const float m[9])
{
	/*
	 * The camera's matrix, then the colours' saturation: the front module's
	 * tuning has no colour matrix at all (its cc12 and cc13 are the identity),
	 * and its pictures looked grey beside the Android camera's. `sat` (1 for the
	 * wide camera) pulls a colour away from its luma and leaves white where it is.
	 */
	static const float luma[3] = { 0.299f, 0.587f, 0.114f };
	float s = isp->sat, a = 1 - s;

	for (int c = 0; c < 3; c++) {
		for (int j = 0; j < 3; j++) {
			float sum = 0;

			for (int k = 0; k < 3; k++) {
				sum += (luma[k] * a + (c == k ? s : 0)) * m[k * 3 + j];
			}
			isp->ccm[c][j] = sum;
		}
	}
}

/*
 * The colour matrix with the white balance's and AE's gains folded in, in the gamma table's steps
 * (per 10-bit step above black): out[c] = sum over j of m[c][j] * value[j] (each value lens-shaded).
 */
struct pipe {
	float           m[3][3];
	bool            identity;
};

static void
pipe_init(const struct isp *isp, struct pipe *p)
{
	p->identity = true;
	for (int c = 0; c < 3; c++) {
		for (int j = 0; j < 3; j++) {
			p->m[c][j] = isp->ccm[c][j] * isp->wb[j] * isp->digital * (LUT_WHITE / (float)WHITE);
			p->identity = p->identity && (c == j ? isp->ccm[c][j] == 1 : isp->ccm[c][j] == 0);
		}
	}
}

static inline uint8_t
curve(const struct isp *isp, float v)
{
	int i = (int)(v + 0.5f);

	return isp->gamma[i < 0 ? 0 : i > 4095 ? 4095 : i];
}

static inline void
pixel(const struct isp *isp, const struct pipe *p, float r, float g, float b, uint8_t *rgb)
{
	if (p->identity) {
		rgb[0] = curve(isp, r * p->m[0][0]);
		rgb[1] = curve(isp, g * p->m[1][1]);
		rgb[2] = curve(isp, b * p->m[2][2]);
		return;
	}
	rgb[0] = curve(isp, p->m[0][0] * r + p->m[0][1] * g + p->m[0][2] * b);
	rgb[1] = curve(isp, p->m[1][0] * r + p->m[1][1] * g + p->m[1][2] * b);
	rgb[2] = curve(isp, p->m[2][0] * r + p->m[2][1] * g + p->m[2][2] * b);
}

/* the lens shading's gains at (u, v), 0 to 1 across the sensor */
static inline void
lsc_at(const struct isp *isp, float u, float v, float g[3])
{
	float gx = u * (LSC_W - 1), gy = v * (LSC_H - 1);
	int x = (int)gx, y = (int)gy;

	x = x < 0 ? 0 : x > LSC_W - 2 ? LSC_W - 2 : x;
	y = y < 0 ? 0 : y > LSC_H - 2 ? LSC_H - 2 : y;
	float fx = gx - x, fy = gy - y;

	for (int c = 0; c < 3; c++) {
		const float (*t)[LSC_W] = isp->lsc.gain[c];

		g[c] = (t[y][x] * (1 - fx) + t[y][x + 1] * fx) * (1 - fy) + (t[y + 1][x] * (1 - fx) + t[y + 1][x + 1] * fx) * fy;
	}
}

struct preview_column {
	uint32_t left;
	float fraction;
};

struct preview_crop {
	uint32_t x, y, width, height;
	uint32_t first_cell, cell_count;
	bool bilinear;
};

/* The horizontal interpolation coordinates are shared by every row in this slice. */
static struct preview_crop
prepare_preview(const struct isp *isp, const struct hakios_camera_frame *f, uint32_t width, uint32_t height,
    struct preview_column *columns)
{
	struct preview_crop area = { .cell_count = 1 };

	crop(isp, f, width, height, &area.x, &area.y, &area.width, &area.height);
	area.bilinear = area.width <= width * 2 && area.height <= height * 2;
	if (area.bilinear) {
		uint32_t last = f->width / 2 - 1;

		for (uint32_t x = 0; x < width; x++) {
			float fx = area.x + (x + 0.5f) * area.width / width - 0.5f;
			uint32_t left = fx < 0 ? 0 : (uint32_t)fx;

			left = left > last ? last : left;
			columns[x] = (struct preview_column){ left, fx < (float)left ? 0 : fx - left };
		}
		uint32_t right = columns[width - 1].left;

		right = right < last ? right + 1 : right;
		area.first_cell = columns[0].left;
		area.cell_count = right - area.first_cell + 1;
	}
	return area;
}

typedef float preview_rgb __attribute__((vector_size(16)));

struct preview_cache {
	preview_rgb *cells[2];
	float (*gains)[3];
	uint32_t cell_rows[2], gain_row;
};

/* A Bayer row can be used by several output rows, and also by the next Bayer pair. */
static const preview_rgb *
preview_cells(struct preview_cache *cache, const struct hakios_camera_frame *f, const uint8_t *raw,
    const struct preview_crop *area, uint32_t row, int red, int green_first, int blue)
{
	unsigned bank = row & 1u;
	preview_rgb *samples = cache->cells[bank];

	if (cache->cell_rows[bank] != row) {
		const uint8_t *top = raw + (size_t)row * 2 * f->stride;

		for (uint32_t x = 0; x < area->cell_count; x++) {
			int values[4];

			cell(top, f->stride, area->first_cell + x, values);
			/* Average the two green sites before weighting the cell. */
			samples[x] = (preview_rgb){
				values[red], (values[green_first] + values[3 - green_first]) * 0.5f, values[blue], 0
			};
		}
		cache->cell_rows[bank] = row;
	}
	return samples;
}

/* one line of the picture as 8-bit R, G, B */
static void
render_line(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, const struct preview_crop *area,
    const struct preview_column *columns, struct preview_cache *cache, uint32_t width, uint32_t height, uint32_t row, uint8_t *rgb)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	int r, b;
	struct pipe p;

	cell_places(f->bayer, &r, &b);
	int green_first = (r == 0 || r == 3) ? 1 : 0, green_second = 3 - green_first;
	pipe_init(isp, &p);
	if (isp->turned) {
		row = height - 1 - row;         /* (and each line from its end, below) */
	}
	if (area->bilinear) {
		/*
		 * Bilinear interpolation across the four neighbouring Bayer cells (used for both zoomed
		 * crops and near-1:1 previews): avoids nearest-neighbour stair-stepping and colour shimmer
		 * in Camera.app's live viewfinder.
		 */
		float fy = area->y + (row + 0.5f) * area->height / height - 0.5f, ty, v_at;
		uint32_t cy0 = fy < 0 ? 0 : (uint32_t)fy, cy1;

		cy0 = cy0 > cells_h - 1 ? cells_h - 1 : cy0;
		cy1 = cy0 + 1 > cells_h - 1 ? cells_h - 1 : cy0 + 1;
		ty = fy < (float)cy0 ? 0 : fy - cy0;
		v_at = cells_h > 1 ? (float)cy0 / (cells_h - 1) : 0;
		const preview_rgb *top = preview_cells(cache, f, raw, area, cy0, r, green_first, b);
		const preview_rgb *bottom = preview_cells(cache, f, raw, area, cy1, r, green_first, b);
		static const float no_shading[3] = { 1, 1, 1 };

		if (isp->lsc.on && cache->gain_row != cy0) {
			for (uint32_t x = 0; x < area->cell_count; x++) {
				float u = cells_w > 1 ? (float)(area->first_cell + x) / (cells_w - 1) : 0;

				lsc_at(isp, u, v_at, cache->gains[x]);
			}
			cache->gain_row = cy0;
		}
		for (uint32_t x = 0; x < width; x++) {
			uint32_t cx0 = columns[x].left, cx1 = cx0 + 1 < cells_w ? cx0 + 1 : cx0;
			cx0 -= area->first_cell;
			cx1 -= area->first_cell;
			float tx = columns[x].fraction;
			const float *gains = isp->lsc.on ? cache->gains[cx0] : no_shading;

			preview_rgb c = top[cx0] * ((1 - tx) * (1 - ty));
			c += top[cx1] * (tx * (1 - ty));
			c += bottom[cx0] * ((1 - tx) * ty);
			c += bottom[cx1] * (tx * ty);
			pixel(isp, &p, c[0] * gains[0], c[1] * gains[1], c[2] * gains[2], rgb + 3 * (isp->turned ? width - 1 - x : x));
		}
		return;
	}
	uint32_t cy = area->y + (uint32_t)((uint64_t)row * area->height / height);
	const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
	uint64_t step = ((uint64_t)area->width << 16) / width, at = (uint64_t)area->x << 16;
	float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0, gains[3] = { 1, 1, 1 };

	for (uint32_t x = 0; x < width; x++, at += step) {
		uint32_t cx = (uint32_t)(at >> 16);
		int v[4];

		cell(top, f->stride, cx, v);
		int g = v[green_first] + v[green_second];
		if (isp->lsc.on) {
			lsc_at(isp, cells_w > 1 ? (float)cx / (cells_w - 1) : 0, v_pos, gains);
		}
		pixel(isp, &p, v[r] * gains[0], g * 0.5f * gains[1], v[b] * gains[2], rgb + 3 * (isp->turned ? width - 1 - x : x));
	}
}

/*
 * Two lines of 8-bit R, G, B as NV12 (BT.601's matrix, which CoreVideo's 420f and 420v and
 * tools/camraw.py take): each pixel's Y (y1 NULL: the second line has none, the picture's last of an
 * odd height), each 2x2's Cb and Cr from the sum of its four. The coefficients in 1/65536ths, video
 * range's scaled to its 219 steps of luma (16 to 235) and 224 of chroma (16 to 240); every value
 * rounded to the nearest step, so that the primaries come back within one step of 0 and 255 (red's and
 * blue's cannot be exact: no 8-bit Y, Cb, Cr is both).
 */
static void
nv12_pair(const uint8_t *rgb0, const uint8_t *rgb1, uint32_t width, uint8_t *y0, uint8_t *y1, uint8_t *uv, bool video_range)
{
	static const int32_t full[9] = { 19595, 38470, 7471, -11058, -21710, 32768, 32768, -27439, -5329 };
	static const int32_t video[9] = { 16829, 33039, 6416, -9714, -19070, 28784, 28784, -24103, -4681 };
	const int32_t *k = video_range ? video : full;
	int32_t oy = (video_range ? 16 << 16 : 0) + (1 << 15);

	for (int l = 0; l < 2; l++) {
		const uint8_t *p = l ? rgb1 : rgb0;
		uint8_t *out = l ? y1 : y0;

		for (uint32_t x = 0; out != NULL && x < width; x++, p += 3) {
			out[x] = (uint8_t)((k[0] * p[0] + k[1] * p[1] + k[2] * p[2] + oy) >> 16);
		}
	}
	for (uint32_t x = 0; x < width; x += 2) {
		uint32_t x1 = x + 1 < width ? x + 1 : x;
		int32_t R = rgb0[3 * x] + rgb0[3 * x1] + rgb1[3 * x] + rgb1[3 * x1];
		int32_t G = rgb0[3 * x + 1] + rgb0[3 * x1 + 1] + rgb1[3 * x + 1] + rgb1[3 * x1 + 1];
		int32_t B = rgb0[3 * x + 2] + rgb0[3 * x1 + 2] + rgb1[3 * x + 2] + rgb1[3 * x1 + 2];
		/*
		 * (the sums are four pixels': 18 bits off, with 128 added and just under half a step to round;
		 * a tie goes down, so that chroma's -127.5, a full colour's, comes out 0 as its +127.5 does 255)
		 */
		int32_t cb = (k[3] * R + k[4] * G + k[5] * B + (128 << 18) + (1 << 17) - 1) >> 18;
		int32_t cr = (k[6] * R + k[7] * G + k[8] * B + (128 << 18) + (1 << 17) - 1) >> 18;

		uv[x] = (uint8_t)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
		uv[x + 1] = (uint8_t)(cr < 0 ? 0 : cr > 255 ? 255 : cr);
	}
	/* A light horizontal smoothing of the chroma: at the gains a dark room needs,
	 * the colour speckles from one sample to the next and the eye reads that as
	 * noise before it reads the luma's own (the still and the preview both take it).
	 */
	uint32_t uv_bytes = width + (width & 1u);
	for (uint32_t x = 2; x + 3 < uv_bytes; x += 2) {
		uv[x] = (uint8_t)((uv[x - 2] + 2 * uv[x] + uv[x + 2] + 2) >> 2);
		uv[x + 1] = (uint8_t)((uv[x - 1] + 2 * uv[x + 1] + uv[x + 3] + 2) >> 2);
	}
}

static void sharpen_rgb_row(uint8_t *row, uint32_t width, uint8_t *tmp, int strength, int coring);

void
isp_render_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint8_t line[2][3 * 8192];
	uint8_t lift_row[3 * 8192];
	uint32_t unity = f->gain_unity ? f->gain_unity : 32;
	int coring = f->gain >= 16 * unity ? 8 : f->gain >= 8 * unity ? 5 : 3;
	int lift = 9 + (isp->zoom > 1.15f ? (int)((isp->zoom - 1) * 6) : 0);

	if (width == 0 || width > 8192 || height == 0) {
		return;
	}
	struct preview_column columns[width];
	struct preview_crop area = prepare_preview(isp, f, width, height, columns);
	preview_rgb cells[2][area.cell_count];
	float gains[isp->lsc.on ? area.cell_count : 1][3];
	struct preview_cache cache = { { cells[0], cells[1] }, gains, { UINT32_MAX, UINT32_MAX }, UINT32_MAX };

	if (f->gain >= 40 * unity) {
		lift = lift > 4 ? 4 : lift;
	} else if (f->gain >= 16 * unity) {
		lift = lift > 6 ? 6 : lift;
	}
	lift = lift > 14 ? 14 : lift;
	for (uint32_t row = first_row & ~1u; row < end_row && row < height; row += 2) {
		bool second = row + 1 < height;

		render_line(isp, f, raw, &area, columns, &cache, width, height, row, line[0]);
		render_line(isp, f, raw, &area, columns, &cache, width, height, second ? row + 1 : row, line[1]);
		if (lift > 0) {
			sharpen_rgb_row(line[0], width, lift_row, lift, coring);
			sharpen_rgb_row(line[1], width, lift_row, lift, coring);
		}
		nv12_pair(line[0], line[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

void
isp_render_bgra(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *out, size_t stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row)
{
	uint8_t line[3 * 8192];

	if (width == 0 || width > 8192 || height == 0) {
		return;
	}
	struct preview_column columns[width];
	struct preview_crop area = prepare_preview(isp, f, width, height, columns);
	preview_rgb cells[2][area.cell_count];
	float gains[isp->lsc.on ? area.cell_count : 1][3];
	struct preview_cache cache = { { cells[0], cells[1] }, gains, { UINT32_MAX, UINT32_MAX }, UINT32_MAX };

	for (uint32_t row = first_row; row < end_row && row < height; row++) {
		uint8_t *o = out + (size_t)row * stride;

		render_line(isp, f, raw, &area, columns, &cache, width, height, row, line);
		for (uint32_t x = 0; x < width; x++) {
			o[4 * x] = line[3 * x + 2];
			o[4 * x + 1] = line[3 * x + 1];
			o[4 * x + 2] = line[3 * x];
			o[4 * x + 3] = 255;
		}
	}
}

/* ---- every pixel: bilinear demosaic -------------------------------------------------------------------- */

/* the colour of each site of a 2x2 cell (0 R, 1 G, 2 B), position y * 2 + x */
static void
cfa(uint32_t bayer, int colour[4])
{
	int r, b;

	cell_places(bayer, &r, &b);
	for (int i = 0; i < 4; i++) {
		colour[i] = i == r ? 0 : i == b ? 2 : 1;
	}
}

/* line y of the frame as values above black (y clamped into the frame) */
static void
unpack_line(const struct hakios_camera_frame *f, const uint8_t *raw, int y, int *out)
{
	y = y < 0 ? 0 : y >= (int)f->height ? (int)f->height - 1 : y;
	const uint8_t *line = raw + (size_t)y * f->stride;

	for (uint32_t x = 0; x + 3 < f->width + 3 && x < f->width; x += 4) {
		const uint8_t *g = line + (x >> 2) * 5;

		for (int i = 0; i < 4 && x + i < f->width; i++) {
			int v = (g[i] << 2 | (g[4] >> (i * 2) & 3)) - (int)f->black;

			out[x + i] = v < 0 ? 0 : v;
		}
	}
}

/*
 * One line (y) at full size as 8-bit R, G, B via Malvar-He-Cutler 5x5 gradient-corrected linear
 * demosaic from lines y - 2 .. y + 2 (l[0..4]): sharper edges and far less zippering than 3x3
 * bilinear, using pure integer arithmetic.
 */
static void
full_line(const struct isp *isp, const struct hakios_camera_frame *f, const int *const l[5], uint32_t y, const int colour[4],
    const struct pipe *p, uint8_t *rgb)
{
	int w = (int)f->width;
	int r_site, b_site;
	float v_pos = f->height > 1 ? (float)y / (f->height - 1) : 0, gains[3] = { 1, 1, 1 };
	float inv_wm1 = w > 1 ? 1.0f / (float)(w - 1) : 0;
	const int *l0 = l[0], *l1 = l[1], *l2 = l[2], *l3 = l[3], *l4 = l[4];

	cell_places(f->bayer, &r_site, &b_site);
	(void)b_site;
	bool r_horiz = ((int)(y & 1) == (r_site >> 1));
	int c0 = colour[(y & 1) * 2], c1 = colour[(y & 1) * 2 + 1];

	for (int x = 0; x < w; x++) {
		int xm1 = x > 0 ? x - 1 : 0;
		int xm2 = x > 1 ? x - 2 : 0;
		int xp1 = x + 1 < w ? x + 1 : w - 1;
		int xp2 = x + 2 < w ? x + 2 : w - 1;
		int C = l2[x];
		int N = l1[x], S = l3[x], W = l2[xm1], E = l2[xp1];
		int NN = l0[x], SS = l4[x], WW = l2[xm2], EE = l2[xp2];
		int NW = l1[xm1], NE = l1[xp1], SW = l3[xm1], SE = l3[xp1];
		int c = (x & 1) ? c1 : c0;
		int R, G, B;

		if (c == 0) {
			R = C;
			G = (4 * C + 2 * (N + S + W + E) - (NN + SS + WW + EE) + 4) >> 3;
			B = (12 * C + 4 * (NW + NE + SW + SE) - 3 * (NN + SS + WW + EE) + 8) >> 4;
		} else if (c == 2) {
			B = C;
			G = (4 * C + 2 * (N + S + W + E) - (NN + SS + WW + EE) + 4) >> 3;
			R = (12 * C + 4 * (NW + NE + SW + SE) - 3 * (NN + SS + WW + EE) + 8) >> 4;
		} else {
			int diag = NW + NE + SW + SE;
			int hval = (10 * C + 8 * (W + E) - 2 * (diag + WW + EE) + (NN + SS) + 8) >> 4;
			int vval = (10 * C + 8 * (N + S) - 2 * (diag + NN + SS) + (WW + EE) + 8) >> 4;

			G = C;
			R = r_horiz ? hval : vval;
			B = r_horiz ? vval : hval;
		}
		R = R < 0 ? 0 : R > WHITE ? WHITE : R;
		G = G < 0 ? 0 : G > WHITE ? WHITE : G;
		B = B < 0 ? 0 : B > WHITE ? WHITE : B;
		if (isp->lsc.on) {
			lsc_at(isp, (float)x * inv_wm1, v_pos, gains);
		}
		pixel(isp, p, (float)R * gains[0], (float)G * gains[1], (float)B * gains[2], rgb + 3 * x);
	}
}

void
isp_render_full_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t width = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[6];
	static __thread uint8_t *rgb[2];
	static __thread uint32_t have;

	if (width > have) {
		for (int i = 0; i < 6; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * width);
		}
		for (int i = 0; i < 2; i++) {
			free(rgb[i]);
			rgb[i] = malloc(3 * (size_t)width);
		}
		have = width;
	}
	cfa(f->bayer, colour);
	pipe_init(isp, &p);
	for (uint32_t row = first_row & ~1u; row < end_row && row < f->height; row += 2) {
		for (int i = 0; i < 6; i++) {
			unpack_line(f, raw, (int)row - 2 + i, lines[i]);
		}
		const int *const above[5] = { lines[0], lines[1], lines[2], lines[3], lines[4] };
		const int *const below[5] = { lines[1], lines[2], lines[3], lines[4], lines[5] };

		bool second = row + 1 < f->height;

		full_line(isp, f, above, row, colour, &p, rgb[0]);
		full_line(isp, f, below, second ? row + 1 : row, colour, &p, rgb[1]);
		nv12_pair(rgb[0], rgb[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

/* one line (y) of the sensor demosaiced, as 8-bit R, G, B (the unpacked lines around it in this thread's l) */
static void
demosaic_row(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t row, const int colour[4],
    const struct pipe *p, int *const l[5], uint8_t *rgb)
{
	for (int i = 0; i < 5; i++) {
		unpack_line(f, raw, (int)row - 2 + i, l[i]);
	}
	full_line(isp, f, (const int *const *)l, row, colour, p, rgb);
}

/* Light 1D coring unsharp for live preview rows (dead-zone threshold keeps dark noise flat). */
static void
sharpen_rgb_row(uint8_t *row, uint32_t width, uint8_t *tmp, int strength, int coring)
{
	if (width < 3 || strength <= 0) {
		return;
	}
	strength = strength > 32 ? 32 : strength;
	memcpy(tmp, row, 3 * (size_t)width);
	/* The RGB bytes use the same filter independently, with adjacent pixels three bytes away. */
	size_t end = 3 * (size_t)(width - 1);

	for (size_t i = 3; i < end; i++) {
		int mid = tmp[i], left = tmp[i - 3], right = tmp[i + 3];
		int d = mid - ((left + right + 1) >> 1);
		int positive = d > coring ? d - coring : 0;
		int negative = d < -coring ? d + coring : 0;

		d = positive + negative;
		d = d > 48 ? 48 : d < -48 ? -48 : d;
		int v = mid + (d * strength) / 8;

		row[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
	}
}

/* 2D 3x3 unsharp mask with noise coring for stills: sharpens both horizontal and vertical edges. */
static void
sharpen_2d_row(const uint8_t *prev, const uint8_t *curr, const uint8_t *next, uint8_t *dst, uint32_t width, int strength,
    int coring)
{
	if (width < 3 || strength <= 0) {
		memcpy(dst, curr, 3 * (size_t)width);
		return;
	}
	strength = strength > 32 ? 32 : strength;
	memcpy(dst, curr, 3);
	memcpy(dst + 3 * (size_t)(width - 1), curr + 3 * (size_t)(width - 1), 3);
	for (uint32_t x = 1; x + 1 < width; x++) {
		size_t o = 3 * (size_t)x;

		for (int c = 0; c < 3; c++) {
			int mid = curr[o + c];
			int avg = (prev[o + c] + next[o + c] + curr[o - 3 + c] + curr[o + 3 + c] + 2) >> 2;
			int d = mid - avg;

			if (d > coring) {
				d -= coring;
			} else if (d < -coring) {
				d += coring;
			} else {
				dst[o + c] = (uint8_t)mid;
				continue;
			}
			d = d > 48 ? 48 : d < -48 ? -48 : d;
			int v = mid + (d * strength) / 8;

			dst[o + c] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
		}
	}
}

static void
scale_still_row(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t r, uint32_t width,
    uint32_t height, uint32_t x0, uint32_t y0, float sx_step, float sy_step, const int colour[4], const struct pipe *p,
    int *const lines[5], uint8_t *rows[2], int32_t cached[2], uint8_t *o)
{
	uint32_t fw = f->width;
	uint32_t at = isp->turned ? height - 1 - r : r;
	float sy = 2.0f * y0 + (at + 0.5f) * sy_step - 0.5f, ty;
	uint32_t sy0 = sy < 0 ? 0 : (uint32_t)sy, sy1, slot[2];

	sy0 = sy0 > f->height - 1 ? f->height - 1 : sy0;
	sy1 = sy0 + 1 > f->height - 1 ? f->height - 1 : sy0 + 1;
	ty = sy < (float)sy0 ? 0 : sy - sy0;
	for (int n = 0; n < 2; n++) {
		uint32_t want = n ? sy1 : sy0;

		if (cached[0] == (int32_t)want || cached[1] == (int32_t)want) {
			slot[n] = cached[0] == (int32_t)want ? 0 : 1;
			continue;
		}
		slot[n] = n == 1 ? slot[0] ^ 1 : cached[0] == (int32_t)sy1 ? 1 : 0;
		demosaic_row(isp, f, raw, want, colour, p, lines, rows[slot[n]]);
		cached[slot[n]] = (int32_t)want;
	}
	const uint8_t *a = rows[slot[0]], *b = rows[slot[1]];

	for (uint32_t x = 0; x < width; x++) {
		float sx = 2.0f * x0 + (x + 0.5f) * sx_step - 0.5f, tx;
		uint32_t sx0 = sx < 0 ? 0 : (uint32_t)sx, sx1;

		sx0 = sx0 > fw - 1 ? fw - 1 : sx0;
		sx1 = sx0 + 1 > fw - 1 ? fw - 1 : sx0 + 1;
		tx = sx < (float)sx0 ? 0 : sx - sx0;
		uint8_t *px = o + 3 * (isp->turned ? width - 1 - x : x);

		for (int c = 0; c < 3; c++) {
			float top = a[3 * sx0 + c] + tx * (a[3 * sx1 + c] - a[3 * sx0 + c]);
			float bottom = b[3 * sx0 + c] + tx * (b[3 * sx1 + c] - b[3 * sx0 + c]);

			px[c] = (uint8_t)(top + ty * (bottom - top) + 0.5f);
		}
	}
}

void
isp_render_still_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t x0, y0, cw, ch, fw = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[5];
	static __thread uint8_t *rows[2], *win[4], *sharp[2];
	static __thread uint32_t have_fw, have_width;
	int32_t cached[2] = { -1, -1 };

	if (fw > have_fw) {
		for (int i = 0; i < 5; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * fw);
		}
		for (int i = 0; i < 2; i++) {
			free(rows[i]);
			rows[i] = malloc(3 * (size_t)fw);
		}
		have_fw = fw;
	}
	if (width > have_width) {
		for (int i = 0; i < 4; i++) {
			free(win[i]);
			win[i] = malloc(3 * (size_t)width);
		}
		for (int i = 0; i < 2; i++) {
			free(sharp[i]);
			sharp[i] = malloc(3 * (size_t)width);
		}
		have_width = width;
	}
	if (lines[4] == NULL || rows[1] == NULL || win[3] == NULL || sharp[1] == NULL) {
		return;
	}
	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
	cfa(f->bayer, colour);
	pipe_init(isp, &p);
	float sx_step = 2.0f * cw / width, sy_step = 2.0f * ch / height;
	uint32_t unity = f->gain_unity ? f->gain_unity : 32;
	int coring = f->gain >= 16 * unity ? 8 : f->gain >= 8 * unity ? 5 : 3;
	int lift = 8 + (int)((isp->zoom > 1 ? isp->zoom - 1 : 0) * 5);

	if (f->gain >= 24 * unity) {
		lift = 5;
	}
	lift = lift > 16 ? 16 : lift;

	uint32_t start = first_row & ~1u;
	uint32_t prev_r = start > 0 ? start - 1 : 0;

	scale_still_row(isp, f, raw, prev_r, width, height, x0, y0, sx_step, sy_step, colour, &p, lines, rows, cached, win[0]);
	if (start < height) {
		scale_still_row(isp, f, raw, start, width, height, x0, y0, sx_step, sy_step, colour, &p, lines, rows, cached, win[1]);
	}
	for (uint32_t row = start; row < end_row && row < height; row += 2) {
		bool second = row + 1 < height;
		uint32_t r1 = second ? row + 1 : row;
		uint32_t r2 = row + 2 < height ? row + 2 : height - 1;

		scale_still_row(isp, f, raw, r1, width, height, x0, y0, sx_step, sy_step, colour, &p, lines, rows, cached, win[2]);
		scale_still_row(isp, f, raw, r2, width, height, x0, y0, sx_step, sy_step, colour, &p, lines, rows, cached, win[3]);
		sharpen_2d_row(win[0], win[1], win[2], sharp[0], width, lift, coring);
		if (second) {
			sharpen_2d_row(win[1], win[2], win[3], sharp[1], width, lift, coring);
		}
		nv12_pair(sharp[0], second ? sharp[1] : sharp[0], width, y + (size_t)row * y_stride,
		    second ? y + (size_t)(row + 1) * y_stride : NULL, uv + (size_t)(row / 2) * uv_stride, video_range);
		/* Slide rows [2, 3] into [0, 1] for the next pair. */
		uint8_t *t0 = win[0], *t1 = win[1];

		win[0] = win[2];
		win[1] = win[3];
		win[2] = t0;
		win[3] = t1;
	}
}

/* ---- lens shading from a flat field --------------------------------------------------------------------- */

bool
isp_lsc_from_flat(struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, float *min_ratio)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2, half_w = cells_w / (LSC_W - 1) / 2, half_h = cells_h / (LSC_H - 1) / 2;
	float level[3][LSC_H][LSC_W], top[3] = { 0, 0, 0 };
	uint32_t clipped = 0, seen = 0;
	int r, b;

	cell_places(f->bayer, &r, &b);
	for (int gy = 0; gy < LSC_H; gy++) {
		for (int gx = 0; gx < LSC_W; gx++) {
			int cx0 = (int)((uint64_t)gx * (cells_w - 1) / (LSC_W - 1)) - (int)half_w;
			int cy0 = (int)((uint64_t)gy * (cells_h - 1) / (LSC_H - 1)) - (int)half_h;
			double sum[3] = { 0, 0, 0 };
			uint32_t n = 0;

			for (int cy = cy0; cy <= cy0 + 2 * (int)half_h; cy += 2) {
				for (int cx = cx0; cx <= cx0 + 2 * (int)half_w; cx += 2) {
					int v[4];

					if (cx < 0 || cy < 0 || cx >= (int)cells_w || cy >= (int)cells_h) {
						continue;
					}
					cell(raw + (size_t)cy * 2 * f->stride, f->stride, (uint32_t)cx, v);
					sum[0] += v[r];
					sum[2] += v[b];
					for (int j = 0; j < 4; j++) {
						sum[1] += j != r && j != b ? v[j] / 2.0 : 0;
						clipped += v[j] > WHITE - 30;
					}
					seen += 4;
					n++;
				}
			}
			for (int c = 0; c < 3; c++) {
				level[c][gy][gx] = n ? (float)(sum[c] / n) : 0;
				top[c] = level[c][gy][gx] > top[c] ? level[c][gy][gx] : top[c];
			}
		}
	}
	/* bright enough to tell shading from noise, and not clipped anywhere that counts */
	if (top[1] < 100 || clipped * 1000 > seen) {
		return false;
	}
	float darkest = 1;

	for (int c = 0; c < 3; c++) {
		for (int gy = 0; gy < LSC_H; gy++) {
			for (int gx = 0; gx < LSC_W; gx++) {
				float l = level[c][gy][gx] > 1 ? level[c][gy][gx] : 1;

				isp->lsc.gain[c][gy][gx] = top[c] / l;
				if (c == 1 && l / top[c] < darkest) {
					darkest = l / top[c];
				}
			}
		}
	}
	isp->lsc.on = true;
	if (min_ratio != NULL) {
		*min_ratio = darkest;
	}
	return true;
}

/* one module's part of a tuning file (tools/camtuning.py): its ranges, and where each range's values are */
static bool
tune_set(const uint8_t **p, const uint8_t *end, struct isp_tune_set *set, size_t floats)
{
	uint32_t n;

	if (end - *p < 4) {
		return false;
	}
	memcpy(&n, *p, 4);
	*p += 4;
	if (n == 0 || n > TUNE_LIGHTS) {
		return false;
	}
	set->lights = n;
	for (uint32_t i = 0; i < n; i++) {
		if (end - *p < 12) {
			return false;
		}
		memcpy(&set->light[i].lux_from, *p, 4);
		memcpy(&set->light[i].lux_to, *p + 4, 4);
		memcpy(&set->light[i].ccts, *p + 8, 4);
		*p += 12;
		if (set->light[i].ccts == 0 || set->light[i].ccts > TUNE_CCTS) {
			return false;
		}
		for (uint32_t j = 0; j < set->light[i].ccts; j++) {
			if ((size_t)(end - *p) < (2 + floats) * 4) {
				return false;
			}
			memcpy(&set->light[i].cct_from[j], *p, 4);
			memcpy(&set->light[i].cct_to[j], *p + 4, 4);
			set->light[i].v[j] = (const float *)(const void *)(*p + 8);     /* (every field is 4 bytes) */
			*p += (2 + floats) * 4;
		}
	}
	return true;
}

bool
isp_load_tuning(struct isp *isp, const char *path)
{
	struct isp_tuning *t = calloc(1, sizeof(*t));
	int fd = open(path, O_RDONLY);
	struct stat st;
	const uint8_t *p, *end;
	bool good = false;

	if (isp->tuning != NULL) {
		free(isp->tuning->file);
		free(isp->tuning);
		isp->tuning = NULL;
	}
	if (t != NULL && fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 8 && st.st_size < (16 << 20) &&
	    (t->file = malloc((size_t)st.st_size)) != NULL && read(fd, t->file, (size_t)st.st_size) == st.st_size) {
		p = t->file;
		end = p + st.st_size;
		good = memcmp(p, "RWCISP02", 8) == 0;
		p += 8;
		good = good && tune_set(&p, end, &t->ccm, 9) && tune_set(&p, end, &t->lsc, 4 * LSC_W * LSC_H) && end - p >= 4;
		if (good) {
			memcpy(&t->refs, p, 4);
			p += 4;
			good = t->refs <= 16 && (size_t)(end - p) >= t->refs * 12;
		}
		if (good) {
			memcpy(t->ref, p, t->refs * 12);
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	if (!good) {
		if (t != NULL) {
			free(t->file);
		}
		free(t);
		return false;
	}
	isp->tuning = t;
	return true;
}

/*
 * Where x falls among ascending ranges [from[i], to[i]]: in one (a = b), or between two (a, b and how
 * far from a's end to b's start, 0 to 1); before the first, the first; after the last, the last.
 */
static void
pick(const float *from, const float *to, uint32_t n, float x, uint32_t *a, uint32_t *b, float *t)
{
	*a = *b = n - 1;
	*t = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (x <= to[i]) {
			*a = *b = i;
			if (i > 0 && x < from[i]) {
				*a = i - 1;
				*t = (x - to[i - 1]) / (from[i] - to[i - 1]);
			}
			return;
		}
	}
}

/* a module's values for this light and temperature: those of the ranges they fall in, or between */
static void
tune_blend(const struct isp_tune_set *set, float lux_index, float cct, size_t floats, float *out)
{
	float from[TUNE_LIGHTS], to[TUNE_LIGHTS], tl;
	uint32_t la, lb;

	for (uint32_t i = 0; i < set->lights; i++) {
		from[i] = set->light[i].lux_from;
		to[i] = set->light[i].lux_to;
	}
	pick(from, to, set->lights, lux_index, &la, &lb, &tl);
	memset(out, 0, floats * sizeof(float));
	for (int k = 0; k < 2; k++) {
		uint32_t l = k ? lb : la, ca, cb;
		float w = k ? tl : 1 - tl, tc;

		if (w == 0) {
			continue;
		}
		pick(set->light[l].cct_from, set->light[l].cct_to, set->light[l].ccts, cct, &ca, &cb, &tc);
		for (size_t i = 0; i < floats; i++) {
			out[i] += w * ((1 - tc) * set->light[l].v[ca][i] + tc * set->light[l].v[cb][i]);
		}
	}
}

void
isp_tune(struct isp *isp, float lux_index, float cct)
{
	const struct isp_tuning *t = isp->tuning;
	float m[9], g[4 * LSC_H * LSC_W];
	const int grid = LSC_H * LSC_W;

	if (t == NULL) {
		return;
	}
	tune_blend(&t->ccm, lux_index, cct, 9, m);
	isp_set_ccm(isp, m);
	tune_blend(&t->lsc, lux_index, cct, 4 * (size_t)grid, g);
	for (int gy = 0; gy < LSC_H; gy++) {
		for (int gx = 0; gx < LSC_W; gx++) {
			int at = gy * LSC_W + gx;

			isp->lsc.gain[0][gy][gx] = g[at];
			isp->lsc.gain[1][gy][gx] = (g[grid + at] + g[2 * grid + at]) / 2;
			isp->lsc.gain[2][gy][gx] = g[3 * grid + at];
		}
	}
	isp->lsc.on = true;
}
