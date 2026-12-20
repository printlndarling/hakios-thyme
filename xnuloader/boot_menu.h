/*
 * OpenCore-style graphical boot picker for xnuloader (freestanding AArch64 UEFI).
 * Renders directly to the GOP BGRX/RGBX framebuffer with integer scaling and
 * polls ST->con_in->read_key_stroke (Vol+/Vol-/Power) with watchdog petting.
 */
#ifndef XNULOADER_BOOT_MENU_H
#define XNULOADER_BOOT_MENU_H

enum boot_menu_choice {
	BOOT_MENU_ANDROID = 0,
	BOOT_MENU_HAKIOS  = 1,
	BOOT_MENU_USB     = 2,
	BOOT_MENU_REBOOT  = 3,
	BOOT_MENU_COUNT   = 4
};

/* Standard 8x8 monochrome bitmap font for printable ASCII (0x20..0x7E), MSB-left. */
static const uint8_t bm_font8x8[95][8] = {
	{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /*   */
	{0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* ! */
	{0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00}, /* " */
	{0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* # */
	{0x18,0x7E,0xC0,0x7C,0x06,0xFC,0x18,0x00}, /* $ */
	{0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* % */
	{0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* & */
	{0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* ' */
	{0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* ( */
	{0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* ) */
	{0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* * */
	{0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* + */
	{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* , */
	{0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* - */
	{0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* . */
	{0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* / */
	{0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00}, /* 0 */
	{0x18,0x38,0x78,0x18,0x18,0x18,0x7E,0x00}, /* 1 */
	{0x7C,0xC6,0x06,0x1C,0x30,0x60,0xFE,0x00}, /* 2 */
	{0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, /* 3 */
	{0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x0C,0x00}, /* 4 */
	{0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, /* 5 */
	{0x38,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, /* 6 */
	{0xFE,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}, /* 7 */
	{0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, /* 8 */
	{0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, /* 9 */
	{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, /* : */
	{0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, /* ; */
	{0x06,0x0C,0x18,0x30,0x18,0x0C,0x06,0x00}, /* < */
	{0x00,0x00,0x7E,0x00,0x7E,0x00,0x00,0x00}, /* = */
	{0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00}, /* > */
	{0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, /* ? */
	{0x7C,0xC6,0xDE,0xDE,0xDC,0xC0,0x7C,0x00}, /* @ */
	{0x38,0x6C,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* A */
	{0xFC,0xC6,0xC6,0xFC,0xC6,0xC6,0xFC,0x00}, /* B */
	{0x7C,0xC6,0xC0,0xC0,0xC0,0xC6,0x7C,0x00}, /* C */
	{0xF8,0xCC,0xC6,0xC6,0xC6,0xCC,0xF8,0x00}, /* D */
	{0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xFE,0x00}, /* E */
	{0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xC0,0x00}, /* F */
	{0x7C,0xC6,0xC0,0xCE,0xC6,0xC6,0x7E,0x00}, /* G */
	{0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* H */
	{0x7E,0x18,0x18,0x18,0x18,0x18,0x7E,0x00}, /* I */
	{0x1E,0x06,0x06,0x06,0xC6,0xC6,0x7C,0x00}, /* J */
	{0xC6,0xCC,0xD8,0xF0,0xD8,0xCC,0xC6,0x00}, /* K */
	{0xC0,0xC0,0xC0,0xC0,0xC0,0xC0,0xFE,0x00}, /* L */
	{0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, /* M */
	{0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, /* N */
	{0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* O */
	{0xFC,0xC6,0xC6,0xFC,0xC0,0xC0,0xC0,0x00}, /* P */
	{0x7C,0xC6,0xC6,0xC6,0xD6,0xCC,0x76,0x00}, /* Q */
	{0xFC,0xC6,0xC6,0xFC,0xD8,0xCC,0xC6,0x00}, /* R */
	{0x7C,0xC6,0xC0,0x7C,0x06,0xC6,0x7C,0x00}, /* S */
	{0xFF,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* T */
	{0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* U */
	{0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00}, /* V */
	{0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* W */
	{0xC6,0x6C,0x38,0x10,0x38,0x6C,0xC6,0x00}, /* X */
	{0xC3,0x66,0x3C,0x18,0x18,0x18,0x18,0x00}, /* Y */
	{0xFE,0x06,0x0C,0x18,0x30,0x60,0xFE,0x00}, /* Z */
	{0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* [ */
	{0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* \ */
	{0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* ] */
	{0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* ^ */
	{0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0x00}, /* _ */
	{0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* ` */
	{0x00,0x00,0x7C,0x06,0x7E,0xC6,0x7E,0x00}, /* a */
	{0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xFC,0x00}, /* b */
	{0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, /* c */
	{0x06,0x06,0x7E,0xC6,0xC6,0xC6,0x7E,0x00}, /* d */
	{0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, /* e */
	{0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* f */
	{0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x7C}, /* g */
	{0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xC6,0x00}, /* h */
	{0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* i */
	{0x0C,0x00,0x1C,0x0C,0x0C,0xCC,0x78,0x00}, /* j */
	{0xC0,0xC0,0xCC,0xD8,0xF0,0xD8,0xCC,0x00}, /* k */
	{0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* l */
	{0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, /* m */
	{0x00,0x00,0xFC,0xC6,0xC6,0xC6,0xC6,0x00}, /* n */
	{0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, /* o */
	{0x00,0x00,0xFC,0xC6,0xC6,0xFC,0xC0,0xC0}, /* p */
	{0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x06}, /* q */
	{0x00,0x00,0xDC,0xE0,0xC0,0xC0,0xC0,0x00}, /* r */
	{0x00,0x00,0x7E,0xC0,0x7C,0x06,0xFC,0x00}, /* s */
	{0x30,0x30,0x7C,0x30,0x30,0x34,0x18,0x00}, /* t */
	{0x00,0x00,0xC6,0xC6,0xC6,0xC6,0x7E,0x00}, /* u */
	{0x00,0x00,0xC6,0xC6,0x6C,0x38,0x10,0x00}, /* v */
	{0x00,0x00,0xC6,0xC6,0xD6,0xFE,0x6C,0x00}, /* w */
	{0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, /* x */
	{0x00,0x00,0xC6,0xC6,0x7E,0x06,0x0C,0x78}, /* y */
	{0x00,0x00,0xFE,0x0C,0x38,0x60,0xFE,0x00}, /* z */
	{0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* { */
	{0x18,0x18,0x18,0x00,0x18,0x18,0x18,0x00}, /* | */
	{0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* } */
	{0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, /* ~ */
};

static uint32_t
bm_rgb(uint8_t r, uint8_t g, uint8_t b)
{
	if (GOP && GOP->mode && GOP->mode->info && GOP->mode->info->pixel_format == 0) {
		return ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
	}
	return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static void
bm_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
	if (SCREEN.base == 0 || x >= SCREEN.width || y >= SCREEN.height) {
		return;
	}
	if (x + w > SCREEN.width) {
		w = SCREEN.width - x;
	}
	if (y + h > SCREEN.height) {
		h = SCREEN.height - y;
	}
	for (uint32_t row = 0; row < h; row++) {
		volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)(SCREEN.base +
		    (uint64_t)(y + row) * SCREEN.stride) + x;
		for (uint32_t col = 0; col < w; col++) {
			dst[col] = color;
		}
	}
}

static void
bm_border(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t t, uint32_t color)
{
	if (w < 2 * t || h < 2 * t) {
		bm_rect(x, y, w, h, color);
		return;
	}
	bm_rect(x, y, w, t, color);
	bm_rect(x, y + h - t, w, t, color);
	bm_rect(x, y + t, t, h - 2 * t, color);
	bm_rect(x + w - t, y + t, t, h - 2 * t, color);
}

static void
bm_char(uint32_t x, uint32_t y, uint32_t scale, uint32_t color, char c)
{
	uint8_t idx = (c >= 0x20 && c <= 0x7E) ? (uint8_t)(c - 0x20) : 0;
	for (uint32_t row = 0; row < 8; row++) {
		uint8_t bits = bm_font8x8[idx][row];
		if (bits == 0) {
			continue;
		}
		for (uint32_t col = 0; col < 8; col++) {
			if (bits & (0x80u >> col)) {
				bm_rect(x + col * scale, y + row * scale, scale, scale, color);
			}
		}
	}
}

static uint32_t
bm_text(uint32_t x, uint32_t y, uint32_t scale, uint32_t color, const char *s)
{
	uint32_t cur = x;
	while (s && *s) {
		bm_char(cur, y, scale, color, *s++);
		cur += 8 * scale;
	}
	return cur - x;
}

static void
bm_fmt_u(char *buf, uint64_t v, int hex, int pad_digits)
{
	char tmp[24];
	int n = 0;
	uint64_t base = hex ? 16 : 10;
	do {
		uint64_t d = v % base;
		tmp[n++] = (char)(d < 10 ? '0' + d : 'A' + (d - 10));
		v /= base;
	} while (v > 0 && n < (int)sizeof(tmp));
	while (n < pad_digits && n < (int)sizeof(tmp)) {
		tmp[n++] = '0';
	}
	for (int i = 0; i < n; i++) {
		buf[i] = tmp[n - 1 - i];
	}
	buf[n] = 0;
}

static void
bm_draw_icon(int idx, uint32_t x, uint32_t y, uint32_t size, uint32_t fg, uint32_t bg)
{
	bm_rect(x, y, size, size, bg);
	bm_border(x, y, size, size, 2, fg);
	if (idx == BOOT_MENU_ANDROID) {
		/* Minimal Android bot head & body silhouette */
		bm_rect(x + 22, y + 18, 5, 10, fg);
		bm_rect(x + size - 27, y + 18, 5, 10, fg);
		bm_rect(x + 20, y + 28, size - 40, 20, fg);
		bm_rect(x + 30, y + 35, 6, 6, bg);
		bm_rect(x + size - 36, y + 35, 6, 6, bg);
		bm_rect(x + 20, y + 52, size - 40, 26, fg);
	} else if (idx == BOOT_MENU_HAKIOS) {
		/* Minimal Apple/Darwin emblem */
		bm_rect(x + size / 2 + 2, y + 14, 12, 10, fg);
		bm_rect(x + 22, y + 28, size - 44, size - 48, fg);
		bm_rect(x + size - 28, y + 38, 8, 18, bg);
	} else if (idx == BOOT_MENU_USB) {
		/* Minimal USB connector / terminal block */
		bm_rect(x + 28, y + 20, size - 56, 16, fg);
		bm_rect(x + 34, y + 25, 6, 6, bg);
		bm_rect(x + size - 40, y + 25, 6, 6, bg);
		bm_rect(x + 20, y + 36, size - 40, 34, fg);
		bm_rect(x + size / 2 - 4, y + 70, 8, 12, fg);
	} else {
		/* Minimal circular/arrow power reset emblem */
		bm_border(x + 22, y + 22, size - 44, size - 44, 6, fg);
		bm_rect(x + size / 2 - 6, y + 16, 12, 14, bg);
		bm_rect(x + size / 2 - 3, y + 14, 6, 28, fg);
	}
}

static const char *payload_kernel_version(void);

static void
boot_menu_render(int selected, int remaining_secs, int total_secs, int paused, uint16_t last_scan, uint16_t last_chr)
{
	if (SCREEN.base == 0 || SCREEN.width < 600 || SCREEN.height < 1000) {
		return;
	}

	static const char *titles[BOOT_MENU_COUNT] = {
		"Android (Stock)",
		"HakiOS 16.5 (iOS)",
		"USB Debug (Fastboot)",
		"Reboot Device"
	};
	static const char *subtitles[BOOT_MENU_COUNT] = {
		"Default: Return to stock Android",
		"Boot Darwin/XNU 8796.121.2",
		"Stay in xnuloader USB mode",
		"Cold reset via UEFI PSCI"
	};

	uint32_t bg        = bm_rgb(0x0E, 0x11, 0x17);
	uint32_t card_bg   = bm_rgb(0x16, 0x1B, 0x22);
	uint32_t card_sel  = bm_rgb(0x1C, 0x25, 0x36);
	uint32_t card_bdr  = bm_rgb(0x30, 0x36, 0x3D);
	uint32_t blue      = bm_rgb(0x0A, 0x84, 0xFF);
	uint32_t text_hi   = bm_rgb(0xE6, 0xED, 0xF3);
	uint32_t text_mid  = bm_rgb(0x8B, 0x94, 0x9E);
	uint32_t divider   = bm_rgb(0x21, 0x26, 0x2D);
	uint32_t accents[BOOT_MENU_COUNT] = {
		bm_rgb(0x3F, 0xB9, 0x50),
		bm_rgb(0x58, 0xA6, 0xFF),
		bm_rgb(0xD2, 0x99, 0x22),
		bm_rgb(0xF8, 0x51, 0x49)
	};

	uint32_t w = SCREEN.width;
	uint32_t margin = 72;
	uint32_t card_w = w - 2 * margin;
	uint32_t card_h = 190;
	uint32_t gap = 36;
	uint32_t list_y = 430;

	/* Background */
	bm_rect(0, 0, SCREEN.width, SCREEN.height, bg);

	/* Header */
	bm_rect(margin, 150, 10, 130, blue);
	bm_text(margin + 36, 154, 4, text_hi, "HakiOS OpenCore");
	bm_text(margin + 36, 206, 3, blue, "Boot Picker");

	const char *ver = payload_kernel_version();
	char ver_line[64];
	const char *pfx = "Xiaomi Mi 10S (thyme) | ";
	const char *tail = (ver && *ver) ? ver : "XNU 8796.121.2";
	int vi = 0;
	for (int j = 0; pfx[j] && vi < 54; j++) {
		ver_line[vi++] = pfx[j];
	}
	int tj = 0;
	while (tail[tj] && vi < 54) {
		ver_line[vi++] = tail[tj++];
	}
	if (tail[tj]) {
		ver_line[51] = '.';
		ver_line[52] = '.';
		ver_line[53] = '.';
		vi = 54;
	}
	ver_line[vi] = 0;
	bm_text(margin + 36, 254, 2, text_mid, ver_line);
	bm_rect(margin, 330, card_w, 2, divider);

	/* Boot entry cards */
	for (int i = 0; i < BOOT_MENU_COUNT; i++) {
		uint32_t cy = list_y + (uint32_t)i * (card_h + gap);
		int sel = (i == selected);
		bm_rect(margin, cy, card_w, card_h, sel ? card_sel : card_bg);
		bm_border(margin, cy, card_w, card_h, sel ? 4 : 2, sel ? blue : card_bdr);
		if (sel) {
			bm_rect(margin, cy, 14, card_h, blue);
		}
		bm_draw_icon(i, margin + 40, cy + 47, 96, accents[i], sel ? card_sel : card_bg);
		bm_text(margin + 172, cy + 52, 4, text_hi, titles[i]);
		bm_text(margin + 172, cy + 110, 2, sel ? text_hi : text_mid, subtitles[i]);
		if (sel) {
			bm_text(margin + card_w - 64, cy + 74, 4, blue, ">");
		}
	}

	/* Countdown bar & status */
	uint32_t bar_y = list_y + BOOT_MENU_COUNT * (card_h + gap) + 70;
	bm_rect(margin, bar_y, card_w, 14, card_bg);
	if (!paused && remaining_secs > 0) {
		int denom = total_secs > 0 ? total_secs : 1;
		int clamped = remaining_secs > denom ? denom : remaining_secs;
		uint32_t fill_w = (card_w * (uint32_t)clamped) / (uint32_t)denom;
		bm_rect(margin, bar_y, fill_w, 14, blue);

		char num[16], status[80];
		bm_fmt_u(num, (uint64_t)remaining_secs, 0, 0);
		const char *p1 = "Auto-booting Android in ";
		const char *p2 = "s...";
		int si = 0;
		for (int k = 0; p1[k]; k++) status[si++] = p1[k];
		for (int k = 0; num[k]; k++) status[si++] = num[k];
		for (int k = 0; p2[k]; k++) status[si++] = p2[k];
		status[si] = 0;
		bm_text(margin, bar_y + 38, 3, text_hi, status);
	} else {
		bm_rect(margin, bar_y, card_w, 14, accents[BOOT_MENU_USB]);
		bm_text(margin, bar_y + 38, 3, accents[BOOT_MENU_USB], "Countdown paused - select OS");
	}

	/* Footer controls & key telemetry */
	uint32_t foot_y = SCREEN.height - 230;
	bm_rect(margin, foot_y - 36, card_w, 2, divider);
	bm_text(margin, foot_y, 3, text_hi, "[Vol+ / Vol-] Move   [Power] Confirm");
	bm_text(margin, foot_y + 52, 2, text_mid, "Failsafe: Watchdog & default route return to Android");

	char scan_hex[8], chr_hex[8], key_line[80];
	bm_fmt_u(scan_hex, last_scan, 1, 4);
	bm_fmt_u(chr_hex, last_chr, 1, 4);
	const char *kp1 = "Last key: scan=0x";
	const char *kp2 = " chr=0x";
	int ki = 0;
	for (int k = 0; kp1[k]; k++) key_line[ki++] = kp1[k];
	for (int k = 0; scan_hex[k]; k++) key_line[ki++] = scan_hex[k];
	for (int k = 0; kp2[k]; k++) key_line[ki++] = kp2[k];
	for (int k = 0; chr_hex[k]; k++) key_line[ki++] = chr_hex[k];
	key_line[ki] = 0;
	bm_text(margin, foot_y + 94, 2, text_mid, key_line);
}

#define BM_ARB_CORE_PA    0x0c440000ULL
#define BM_ARB_CNFG_PA    0x0c40a000ULL
#define BM_ARB_OBS_PA     0x0e600000ULL
#define BM_ARB_VERSION    0x000u
#define BM_ARB_FEATURES   0x004u
#define BM_ARB_OWNER(n)   (0x700u + 4u * (n))
#define BM_ARB_CHANNEL(n) (0x900u + 4u * (n))
#define BM_OBS_COMMAND    0x00u
#define BM_OBS_STATUS     0x08u
#define BM_OBS_DATA0      0x18u
#define BM_OBS_DONE       0x1u
#define BM_OBS_ERRORS     0x0eu
#define BM_OBS_READ_LONG  (1u << 27)
#define BM_PON_PPID       0x0008u
#define BM_PON_RT_STATUS  0x0810u
#define BM_NO_APID        0xffffu

static uint32_t
bm_mmio_read(uint64_t addr)
{
	uint32_t v = *(volatile uint32_t *)(uintptr_t)addr;
	__asm__ volatile("dmb oshld" ::: "memory");
	return v;
}

static void
bm_mmio_write(uint64_t addr, uint32_t v)
{
	*(volatile uint32_t *)(uintptr_t)addr = v;
	__asm__ volatile("dsb osh" ::: "memory");
}

static uint16_t
bm_pon_find_apid(void)
{
	uint32_t version = bm_mmio_read(BM_ARB_CORE_PA + BM_ARB_VERSION);
	uint32_t channels = bm_mmio_read(BM_ARB_CORE_PA + BM_ARB_FEATURES) & 0x7ffu;
	uint16_t found = BM_NO_APID;

	if (version < 0x50000000u || version >= 0x70000000u || channels == 0 || channels > 512) {
		return BM_NO_APID;
	}
	for (uint32_t ch = 0; ch < channels; ch++) {
		uint32_t map = bm_mmio_read(BM_ARB_CORE_PA + BM_ARB_CHANNEL(ch));
		if (map == 0 || ((map >> 8) & 0xfffu) != BM_PON_PPID) {
			continue;
		}
		uint32_t owner = bm_mmio_read(BM_ARB_CNFG_PA + BM_ARB_OWNER(ch)) & 7u;
		if (found == BM_NO_APID || owner == 0) {
			found = (uint16_t)ch;
		}
	}
	return found;
}

static int
bm_pon_read_rt(uint16_t apid, uint8_t *out)
{
	if (apid == BM_NO_APID) {
		return 0;
	}
	uint64_t base = BM_ARB_OBS_PA + 0x80ULL * apid;
	bm_mmio_write(base + BM_OBS_COMMAND, BM_OBS_READ_LONG | ((uint32_t)(BM_PON_RT_STATUS & 0xffu) << 4));
	for (uint32_t i = 0; i < 2000; i++) {
		uint32_t st = bm_mmio_read(base + BM_OBS_STATUS);
		if (st & BM_OBS_DONE) {
			if (st & BM_OBS_ERRORS) {
				return 0;
			}
			*out = (uint8_t)bm_mmio_read(base + BM_OBS_DATA0);
			return 1;
		}
	}
	return 0;
}

static int
boot_menu_run(int default_choice, int timeout_secs)
{
	int selected = default_choice;
	int paused = (timeout_secs <= 0);
	int remaining = timeout_secs;
	uint64_t ticks = 0;
	uint16_t last_scan = 0, last_chr = 0;
	uint16_t pon_apid = bm_pon_find_apid();
	int pwr_armed = 0, pwr_prev = 0;

	if (selected < 0 || selected >= BOOT_MENU_COUNT) {
		selected = BOOT_MENU_ANDROID;
	}

	/* Flush any buffered keystroke from UEFI before rendering. */
	if (ST && ST->con_in && ST->con_in->read_key_stroke) {
		efi_input_key k;
		for (int i = 0; i < 16; i++) {
			if (EFI_ERROR(ST->con_in->read_key_stroke(ST->con_in, &k))) {
				break;
			}
		}
	}

	boot_menu_render(selected, remaining, timeout_secs, paused, last_scan, last_chr);

	for (;;) {
		wdt_pet();

		if (pon_apid != BM_NO_APID) {
			uint8_t pon = 0;
			if (bm_pon_read_rt(pon_apid, &pon)) {
				int pwr_now = (pon & 1u) ? 1 : 0;
				if (!pwr_armed) {
					if (!pwr_now) {
						pwr_armed = 1;
						pwr_prev = 0;
					}
				} else if (!pwr_prev && pwr_now) {
					print("boot_menu: PM8150 power confirm\n");
					return selected;
				} else {
					pwr_prev = pwr_now;
				}
			}
		}

		if (ST && ST->con_in && ST->con_in->read_key_stroke) {
			efi_input_key k;
			while (!EFI_ERROR(ST->con_in->read_key_stroke(ST->con_in, &k))) {
				last_scan = k.scan_code;
				last_chr = (uint16_t)k.unicode_char;
				paused = 1;
				print("boot_menu: key scan=%x chr=%x\n", (uint64_t)last_scan, (uint64_t)last_chr);

				if (k.scan_code == 0x01) {
					selected = (selected + BOOT_MENU_COUNT - 1) % BOOT_MENU_COUNT;
				} else if (k.scan_code == 0x02) {
					selected = (selected + 1) % BOOT_MENU_COUNT;
				} else if (k.scan_code == 0x17) {
					return BOOT_MENU_USB;
				} else if (k.unicode_char == '\r' || k.unicode_char == '\n' || k.unicode_char == ' ') {
					return selected;
				}
				boot_menu_render(selected, remaining, timeout_secs, paused, last_scan, last_chr);
			}
		}

		BS->stall(20000); /* 20 ms polling cadence */
		if (!paused) {
			ticks++;
			if (ticks >= 50) {
				ticks = 0;
				if (remaining > 0) {
					remaining--;
				}
				if (remaining <= 0) {
					return default_choice;
				}
				boot_menu_render(selected, remaining, timeout_secs, paused, last_scan, last_chr);
			}
		}
	}
}

static void
boot_menu_splash(const char *title, const char *subtitle)
{
	if (SCREEN.base == 0 || SCREEN.width < 600 || SCREEN.height < 1000) {
		return;
	}
	uint32_t bg       = bm_rgb(0x0E, 0x11, 0x17);
	uint32_t card_bg  = bm_rgb(0x16, 0x1B, 0x22);
	uint32_t card_bdr = bm_rgb(0x30, 0x36, 0x3D);
	uint32_t blue     = bm_rgb(0x0A, 0x84, 0xFF);
	uint32_t text_hi  = bm_rgb(0xE6, 0xED, 0xF3);
	uint32_t text_mid = bm_rgb(0x8B, 0x94, 0x9E);

	uint32_t card_w = SCREEN.width - 144;
	uint32_t card_h = 260;
	uint32_t cx = 72;
	uint32_t cy = (SCREEN.height - card_h) / 2;

	bm_rect(0, 0, SCREEN.width, SCREEN.height, bg);
	bm_rect(cx, cy, card_w, card_h, card_bg);
	bm_border(cx, cy, card_w, card_h, 2, card_bdr);
	bm_rect(cx, cy, card_w, 10, blue);

	uint32_t tlen = 0;
	while (title && title[tlen]) {
		tlen++;
	}
	uint32_t tx = cx + (card_w > tlen * 32 ? (card_w - tlen * 32) / 2 : 36);
	bm_text(tx, cy + 78, 4, text_hi, title);

	uint32_t slen = 0;
	while (subtitle && subtitle[slen]) {
		slen++;
	}
	uint32_t sx = cx + (card_w > slen * 16 ? (card_w - slen * 16) / 2 : 36);
	bm_text(sx, cy + 160, 2, text_mid, subtitle);
}

#endif /* XNULOADER_BOOT_MENU_H */
