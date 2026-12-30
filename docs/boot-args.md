# Boot-arguments

Made by `tools/boot-args.py --markdown`; CI fails if it is out of date with the source (`tools/boot-args.py --check`).

Every argument that the kernel, the loader or user space of this port reads, and which file reads it. **565 arguments**: 485 read by the kernel, 19 by the loader, 75 by user space (one is read in more than one place).

This is a catalogue of what exists and who reads it, not a manual. What an argument means is in the head of the file that reads it. The stable switches have a symbol in the configuration (`tools/hakios-config.py help SYMBOL`, `docs/configs.md`); the rest are the knobs of bring-up (a driver's steps, pauses, traces, test modes) and can change with the driver. Any of them can be given in a configuration with `CONFIG_BOOTARGS="name=value ..."`, which checks that each name is in this list. What the arguments of the two Metal paths do: [Metal on the Adreno](reference/metal.md#boot-arguments).

Layers: **K** the kernel, **L** the loader, **U** user space (through `sysctl kern.bootargs`).

## GPU and display (100)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `adreno` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO` |  |
| `adreno_blind` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_BLIND` |  |
| `adreno_dirty` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_DIRTY` |  |
| `adreno_fine` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_FINE` |  |
| `adreno_keep` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_KEEP` |  |
| `adreno_only` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_ONLY` |  |
| `adreno_pause` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_PAUSE` |  |
| `adreno_return` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_RETURN` |  |
| `adreno_skip` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_SKIP` |  |
| `adreno_speed` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_SPEED` |  |
| `adreno_stream1` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_STREAM1` |  |
| `adreno_watch` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_ADRENO_WATCH` |  |
| `disp_blank` | K | `hakios.thyme_display.c` | `CONFIG_DISP_BLANK` |  |
| `display_probe` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_DISPLAY_PROBE` |  |
| `fb_beam` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_BEAM` |  |
| `fb_beat` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_BEAT` |  |
| `fb_ca_hz` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_CA_HZ` |  |
| `fb_clean` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_CLEAN` |  |
| `fb_diff` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DIFF` |  |
| `fb_direct` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DIRECT` |  |
| `fb_dump` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DUMP` |  |
| `fb_dump_every` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DUMP_EVERY` |  |
| `fb_dump_times` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_DUMP_TIMES` |  |
| `fb_filter` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_FILTER` |  |
| `fb_frameinfo` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_FRAMEINFO` |  |
| `fb_hz` | K | `MiniIOMobileFramebuffer.cpp`, `hakios.thyme_display.c` | `CONFIG_FB_HZ` |  |
| `fb_intf` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_INTF` |  |
| `fb_measure` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_MEASURE` |  |
| `fb_pri` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_PRI` |  |
| `fb_queue` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_QUEUE` |  |
| `fb_swapwait` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_SWAPWAIT` |  |
| `fb_te_sync` | K | `hakios.thyme_display.c` | `CONFIG_FB_TE_SYNC` |  |
| `fb_threads` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FB_THREADS` |  |
| `fbheight` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBHEIGHT` |  |
| `fbscale` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBSCALE` |  |
| `fbsubtype` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBSUBTYPE` |  |
| `fbtrace` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_FBTRACE` |  |
| `fbwidth` | KU | `MiniIOMobileFramebuffer.cpp`, `inject_sb.c` | `CONFIG_FBWIDTH` |  |
| `glaudit` | U | `eagl.c` | `CONFIG_GLAUDIT` |  |
| `glblit` | U | `eagl.c` | `CONFIG_GLBLIT` |  |
| `glcensus` | U | `eagl.c` | `CONFIG_GLCENSUS` |  |
| `glcopy` | U | `eagl.c` | `CONFIG_GLCOPY` |  |
| `glenv` | U | `eagl.c` | `CONFIG_GLENV` |  |
| `glfetch` | U | `eagl.c` | `CONFIG_GLFETCH` |  |
| `glframes` | U | `eagl.c` | `CONFIG_GLFRAMES` |  |
| `glgroup` | U | `eagl.c` | `CONFIG_GLGROUP` |  |
| `glnumbers` | U | `eagl.c` | `CONFIG_GLNUMBERS` |  |
| `glplain` | U | `eagl.c` | `CONFIG_GLPLAIN` |  |
| `glprecision` | U | `eagl.c` | `CONFIG_GLPRECISION` |  |
| `glprof` | U | `eagl.c` | `CONFIG_GLPROF` |  |
| `glshaders` | U | `eagl.c` | `CONFIG_GLSHADERS` |  |
| `glshow` | U | `eagl.c` | `CONFIG_GLSHOW` |  |
| `glshow_part` | U | `eagl.c` | `CONFIG_GLSHOW_PART` |  |
| `glshow_zoom` | U | `eagl.c` | `CONFIG_GLSHOW_ZOOM` |  |
| `glskip` | U | `eagl.c` | `CONFIG_GLSKIP` |  |
| `glslow` | U | `eagl.c` | `CONFIG_GLSLOW` |  |
| `glstill` | U | `eagl.c` | `CONFIG_GLSTILL` |  |
| `glsync` | U | `eagl.c` | `CONFIG_GLSYNC` |  |
| `gltrace` | U | `eagl.c` | `CONFIG_GLTRACE` |  |
| `gltrace_at` | U | `eagl.c` | `CONFIG_GLTRACE_AT` |  |
| `gltrace_corners` | U | `eagl.c` | `CONFIG_GLTRACE_CORNERS` |  |
| `gltrace_draws` | U | `eagl.c` | `CONFIG_GLTRACE_DRAWS` |  |
| `gltrace_frames` | U | `eagl.c` | `CONFIG_GLTRACE_FRAMES` |  |
| `gltrace_function` | U | `eagl.c` | `CONFIG_GLTRACE_FUNCTION` |  |
| `gltrace_lit` | U | `eagl.c` | `CONFIG_GLTRACE_LIT` |  |
| `gltrace_look` | U | `eagl.c` | `CONFIG_GLTRACE_LOOK` |  |
| `gltrace_place` | U | `eagl.c` | `CONFIG_GLTRACE_PLACE` |  |
| `gltrace_shaders` | U | `eagl.c` | `CONFIG_GLTRACE_SHADERS` |  |
| `gltrace_uniforms` | U | `eagl.c` | `CONFIG_GLTRACE_UNIFORMS` |  |
| `glwait` | U | `eagl.c` | `CONFIG_GLWAIT` |  |
| `gpu` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_GPU` |  |
| `gpu_boost` | K | `hakios.thyme_adreno.c` | `CONFIG_GPU_BOOST` |  |
| `gpu_cached` | K | `hakios.gpu.cpp`, `hakios.thyme_gpu.cpp` | `CONFIG_GPU_CACHED` |  |
| `gpu_dvfs` | K | `hakios.thyme_adreno.c` | `CONFIG_GPU_DVFS` |  |
| `gpu_dvfs_work` | K | `hakios.thyme_adreno.c` | `CONFIG_GPU_DVFS_WORK` |  |
| `gpu_exact` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_GPU_EXACT` |  |
| `gpu_keep` | K | `hakios.gpu.cpp`, `hakios.thyme_gpu.cpp` | `CONFIG_GPU_KEEP` |  |
| `gpu_log` | K | `hakios.adreno.c`, `hakios.thyme_adreno.c` | `CONFIG_GPU_LOG` |  |
| `gpu_oob_idle` | K | `hakios.thyme_adreno.c` | `CONFIG_GPU_OOB_IDLE` |  |
| `gpu_slumber` | K | `hakios.thyme_adreno.c` | `CONFIG_GPU_SLUMBER` |  |
| `hakios_kver` | K | `MiniIOMobileFramebuffer.cpp`, `hakios.version.c` |  | the loader (from the payload's kernel.ver) |
| `hdb_screen` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_HDB_SCREEN` |  |
| `metal` | KU | `HakiosMetal.m`, `MiniIOMobileFramebuffer.cpp`, `inject_sb.c` | `CONFIG_METAL` |  |
| `panel_dsi_probe` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_DSI_PROBE` |  |
| `panel_rate_gpio` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_RATE_GPIO` |  |
| `panel_seq` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_SEQ` |  |
| `panel_te_dcs` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_TE_DCS` |  |
| `panel_te_probe` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_TE_PROBE` |  |
| `panel_te_rate` | K | `hakios.thyme_display.c` | `CONFIG_PANEL_TE_RATE` |  |
| `rec_mb` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_MB` |  |
| `rec_ring` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_RING` |  |
| `rec_secs` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_SECS` |  |
| `rec_start` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_START` |  |
| `rec_step` | K | `MiniIOMobileFramebuffer.cpp` | `CONFIG_REC_STEP` |  |
| `surf_clear` | K | `MiniIOSurface.cpp` | `CONFIG_SURF_CLEAR` |  |
| `surf_wrap` | K | `MiniIOSurface.cpp` | `CONFIG_SURF_WRAP` |  |
| `surftrace` | K | `MiniIOSurface.cpp` | `CONFIG_SURFTRACE` |  |
| `surftrace_of` | K | `MiniIOSurface.cpp` | `CONFIG_SURFTRACE_OF` |  |
| `touch_lat` | KU | `HakiosMetalCA.m`, `MiniIOMobileFramebuffer.cpp`, `eagl.c`, `hakios.goodix.c`, `hakios.gpu.cpp`, `hakios.input.c`, `hakios.thyme_gpu.cpp`, `inject.c`, `inject_sb.c` | `CONFIG_TOUCH_LAT` |  |
| `vblur` | U | `eagl.c` | `CONFIG_VBLUR` |  |

## Security stand-ins (2)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `privs` | K | `kern_minimac.c` | `CONFIG_PRIVS` |  |
| `sbx` | K | `kern_minimac.c` | `CONFIG_SBX` |  |

## Wi-Fi (35)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `umi_wifi_return` | K | `hakios.thyme_qca6390.c` | `CONFIG_UMI_WIFI_RETURN` |  |
| `umi_wifi_step` | K | `hakios.thyme_qca6390.c` | `CONFIG_UMI_WIFI_STEP` |  |
| `wifi` | K | `hakios.thyme_qca6390.c`, `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI` |  |
| `wifi_again` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_AGAIN` |  |
| `wifi_ask` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_ASK` |  |
| `wifi_aspm` | K | `hakios.thyme_qca6390.c` | `CONFIG_WIFI_ASPM` |  |
| `wifi_ba` | K | `lx_80211.c` | `CONFIG_WIFI_BA` | implied by wifi=1 |
| `wifi_cal` | K | `hakios.thyme_wlfw.c`, `hakios.wlfw.c` | `CONFIG_WIFI_CAL` |  |
| `wifi_dirty` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_DIRTY` |  |
| `wifi_file` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_FILE` |  |
| `wifi_fine` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_FINE` |  |
| `wifi_hold` | K | `lx_bus.c` | `CONFIG_WIFI_HOLD` |  |
| `wifi_irq` | K | `lx_bus.c` | `CONFIG_WIFI_IRQ` | implied by wifi=1 |
| `wifi_join` | K | `lx_bus.c` | `CONFIG_WIFI_JOIN` |  |
| `wifi_keep` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_KEEP` | implied by wifi=1 |
| `wifi_listen` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_LISTEN` |  |
| `wifi_loud` | K | `hakios.thyme_lx.c`, `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_LOUD` |  |
| `wifi_lx` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c`, `lx_bus.c` | `CONFIG_WIFI_LX` | implied by wifi=1 (as 2) |
| `wifi_lx_step` | K | `lx_base.c` | `CONFIG_WIFI_LX_STEP` |  |
| `wifi_mac` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_MAC` |  |
| `wifi_mission` | K | `hakios.thyme_wlfw.c`, `hakios.wlfw.c` | `CONFIG_WIFI_MISSION` |  |
| `wifi_new` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_NEW` |  |
| `wifi_pause` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_PAUSE` |  |
| `wifi_quiet` | K | `lx_bus.c` | `CONFIG_WIFI_QUIET` |  |
| `wifi_radio_read` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_RADIO_READ` |  |
| `wifi_ready` | K | `hakios.thyme_wlfw.c`, `hakios.wlfw.c` | `CONFIG_WIFI_READY` |  |
| `wifi_return` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_RETURN` |  |
| `wifi_scan` | K | `lx_bus.c` | `CONFIG_WIFI_SCAN` |  |
| `wifi_smmu` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_SMMU` | implied by wifi=1 (as 2) |
| `wifi_station` | K | `lx_bus.c` | `CONFIG_WIFI_STATION` | implied by wifi=1 |
| `wifi_step` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_STEP` |  |
| `wifi_umi` | K | `lx_base.c`, `lx_bus.c` | `CONFIG_WIFI_UMI` |  |
| `wifi_wait` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_WAIT` |  |
| `wifi_watch` | K | `hakios.thyme_wifi.c`, `hakios.wifi.c` | `CONFIG_WIFI_WATCH` |  |
| `wifi_wide` | K | `lx_80211.c` | `CONFIG_WIFI_WIDE` | implied by wifi=1 |

## Bluetooth (4)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `bt` | K | `hakios.bt.c`, `hakios.thyme_bluetooth.c` | `CONFIG_BT` |  |
| `bt_baud` | K | `hakios.thyme_bluetooth.c` | `CONFIG_BT_BAUD` |  |
| `umi_bt` | K | `hakios.thyme_bluetooth.c` | `CONFIG_UMI_BT` |  |
| `umi_bt_probe` | K | `hakios.thyme_bluetooth.c` | `CONFIG_UMI_BT_PROBE` |  |

## Cellular (53)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `modem` | K | `hakios.mpss.c` | `CONFIG_MODEM` |  |
| `modem_again` | K | `hakios.mpss.c` | `CONFIG_MODEM_AGAIN` |  |
| `modem_apn` | K | `hakios.mpss.c` | `CONFIG_MODEM_APN` |  |
| `modem_buffer` | K | `hakios.mpss.c` | `CONFIG_MODEM_BUFFER` |  |
| `modem_data_nobind` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_NOBIND` |  |
| `modem_data_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_OFF` |  |
| `modem_data_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_DATA_WAIT` |  |
| `modem_dpm_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_DPM_OFF` |  |
| `modem_ipa` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA` |  |
| `modem_ipa_bus_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_BUS_OFF` |  |
| `modem_ipa_data_off` | K | `hakios.ipa.c` | `CONFIG_MODEM_IPA_DATA_OFF` |  |
| `modem_ipa_data_trace` | K | `hakios.cell.c`, `hakios.ipa.c` | `CONFIG_MODEM_IPA_DATA_TRACE` |  |
| `modem_ipa_fw` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW` |  |
| `modem_ipa_fw_at` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_FW_AT` |  |
| `modem_ipa_gsi_enable` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_GSI_ENABLE` |  |
| `modem_ipa_item` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_ITEM` |  |
| `modem_ipa_no_probe` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_NO_PROBE` |  |
| `modem_ipa_quiet` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_QUIET` |  |
| `modem_ipa_raw` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_RAW` |  |
| `modem_ipa_routes` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_ROUTES` |  |
| `modem_ipa_skip_uc` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SKIP_UC` |  |
| `modem_ipa_smmu_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_IPA_SMMU_OFF` |  |
| `modem_keep` | K | `hakios.mpss.c` | `CONFIG_MODEM_KEEP` |  |
| `modem_listen` | K | `hakios.mpss.c` | `CONFIG_MODEM_LISTEN` |  |
| `modem_nas_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_NAS_WAIT` |  |
| `modem_new` | K | `hakios.mpss.c` | `CONFIG_MODEM_NEW` |  |
| `modem_no_ipa_qmi` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_IPA_QMI` |  |
| `modem_no_nav` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_NAV` |  |
| `modem_no_tftp` | K | `hakios.mpss.c` | `CONFIG_MODEM_NO_TFTP` |  |
| `modem_online` | K | `hakios.mpss.c` | `CONFIG_MODEM_ONLINE` |  |
| `modem_pause` | K | `hakios.mpss.c` | `CONFIG_MODEM_PAUSE` |  |
| `modem_return` | K | `hakios.mpss.c` | `CONFIG_MODEM_RETURN` |  |
| `modem_rmtfs_delay` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_DELAY` |  |
| `modem_rmtfs_rw_fake` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_RW_FAKE` |  |
| `modem_rmtfs_rw_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_RMTFS_RW_OFF` |  |
| `modem_share_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SHARE_OFF` |  |
| `modem_share_test` | K | `hakios.mpss.c` | `CONFIG_MODEM_SHARE_TEST` |  |
| `modem_sim_probe_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SIM_PROBE_OFF` |  |
| `modem_sim_switch_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_SIM_SWITCH_OFF` |  |
| `modem_step` | K | `hakios.mpss.c` | `CONFIG_MODEM_STEP` |  |
| `modem_wait` | K | `hakios.mpss.c` | `CONFIG_MODEM_WAIT` |  |
| `modem_wda_off` | K | `hakios.mpss.c` | `CONFIG_MODEM_WDA_OFF` |  |
| `soc_cmd_db` | K | `hakios.mpss.c` | `CONFIG_SOC_CMD_DB` |  |
| `soc_gsi_base` | K | `hakios.ipa.c` | `CONFIG_SOC_GSI_BASE` |  |
| `soc_imem` | K | `hakios.mpss.c` | `CONFIG_SOC_IMEM` |  |
| `soc_ipa_base` | K | `hakios.ipa.c` | `CONFIG_SOC_IPA_BASE` |  |
| `soc_ipa_fw` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_FW` |  |
| `soc_ipa_stream` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_STREAM` |  |
| `soc_ipa_stream_uc` | K | `hakios.mpss.c` | `CONFIG_SOC_IPA_STREAM_UC` |  |
| `soc_mpss_mem` | K | `hakios.mpss.c` | `CONFIG_SOC_MPSS_MEM` |  |
| `soc_pas_ipa` | K | `hakios.mpss.c` | `CONFIG_SOC_PAS_IPA` |  |
| `soc_pas_mpss` | K | `hakios.mpss.c` | `CONFIG_SOC_PAS_MPSS` |  |
| `soc_smem` | K | `hakios.mpss.c`, `hakios.socinfo.c` | `CONFIG_SOC_SMEM` |  |

## Audio and battery (48)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `adsp` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP` |  |
| `adsp_again` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_AGAIN` |  |
| `adsp_apr_wait` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_APR_WAIT` |  |
| `adsp_keep` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_KEEP` |  |
| `adsp_listen` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_LISTEN` |  |
| `adsp_new` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_NEW` |  |
| `adsp_pause` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_PAUSE` |  |
| `adsp_return` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_RETURN` |  |
| `adsp_start_delay` | K | `hakios.thyme_adsp.c` | `CONFIG_ADSP_START_DELAY` |  |
| `adsp_step` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_STEP` |  |
| `adsp_umi` | K | `hakios.thyme_adsp.c`, `hakios.thyme_sound.c` | `CONFIG_ADSP_UMI` |  |
| `adsp_wait` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c` | `CONFIG_ADSP_WAIT` |  |
| `battery` | KL | `hakios.adsp.c`, `hakios.battery.c`, `hakios.thyme_adsp.c`, `hakios.thyme_slpi.c`, `loader.c` | `CONFIG_BATTERY` |  |
| `battery_shared_pa` | K | `hakios.battery.c` |  | the loader (the address of its charger page) |
| `battery_stop` | K | `hakios.battguard.c` | `CONFIG_BATTERY_STOP` |  |
| `battery_stop_poll` | K | `hakios.battguard.c` | `CONFIG_BATTERY_STOP_POLL` |  |
| `battmgr` | K | `hakios.adsp.c`, `hakios.thyme_adsp.c`, `hakios.thyme_slpi.c` | `CONFIG_BATTMGR` |  |
| `mic` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC` |  |
| `mic_adc` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_ADC` |  |
| `mic_channels` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_CHANNELS` |  |
| `mic_chmask` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_CHMASK` |  |
| `mic_dmic` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_DMIC` |  |
| `mic_dmic_probe` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_DMIC_PROBE` |  |
| `mic_input` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_INPUT` |  |
| `mic_main` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_MAIN` |  |
| `mic_path` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_PATH` |  |
| `mic_reset_mux` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_RESET_MUX` |  |
| `mic_secs` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_SECS` |  |
| `mic_stage` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_STAGE` |  |
| `mic_tap` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_TAP` |  |
| `mic_tap_count` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_TAP_COUNT` |  |
| `mic_tap_on_ms` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_TAP_ON_MS` |  |
| `mic_tap_period_ms` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_TAP_PERIOD_MS` |  |
| `mic_tap_start_ms` | K | `hakios.thyme_mic.c` | `CONFIG_MIC_TAP_START_MS` |  |
| `mic_test` | K | `hakios.mic.c`, `hakios.thyme_mic.c` | `CONFIG_MIC_TEST` |  |
| `rec_sound` | K | `hakios.audio.c` | `CONFIG_REC_SOUND` |  |
| `rec_sound_fed` | K | `hakios.audio.c` | `CONFIG_REC_SOUND_FED` |  |
| `rec_sound_mic` | K | `hakios.audio.c` | `CONFIG_REC_SOUND_MIC` |  |
| `sound` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND` |  |
| `sound_below` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND_BELOW` |  |
| `sound_channel` | K | `hakios.thyme_sound.c` | `CONFIG_SOUND_CHANNEL` |  |
| `sound_gain` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND_GAIN` |  |
| `sound_guard_as` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND_GUARD_AS` |  |
| `sound_pause` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND_PAUSE` |  |
| `sound_secs` | K | `hakios.sound.c`, `hakios.thyme_sound.c` | `CONFIG_SOUND_SECS` |  |
| `speaker_probe` | K | `hakios.speaker.c`, `hakios.thyme_speaker.c` | `CONFIG_SPEAKER_PROBE` |  |
| `umi_amp_probe` | K | `hakios.thyme_speaker.c` | `CONFIG_UMI_AMP_PROBE` |  |
| `virtio_sound` | K | `hakios.virtio_sound.c` | `CONFIG_VIRTIO_SOUND` |  |

## Cameras (13)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `cam` | KL | `hakios.camera.c`, `hakios.thyme_camera.c`, `loader.c` | `CONFIG_CAM` |  |
| `cam_after` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_AFTER` |  |
| `cam_fake` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_FAKE` |  |
| `cam_fake_fps` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_FAKE_FPS` |  |
| `cam_frames` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_FRAMES` |  |
| `cam_gain` | K | `hakios.camera.c`, `hakios.thyme_camera.c`, `hakios.thyme_umi_camera.c` | `CONFIG_CAM_GAIN` |  |
| `cam_keep_mb` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_KEEP_MB` |  |
| `cam_mode` | K | `hakios.camera.c`, `hakios.thyme_camera.c`, `hakios.thyme_umi_camera.c` | `CONFIG_CAM_MODE` |  |
| `cam_pattern` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_PATTERN` |  |
| `cam_sensor` | K | `hakios.camera.c`, `hakios.thyme_camera.c`, `hakios.thyme_umi_camera.c` | `CONFIG_CAM_SENSOR` |  |
| `cam_settle` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_SETTLE` |  |
| `cam_shutter` | K | `hakios.camera.c`, `hakios.thyme_camera.c`, `hakios.thyme_umi_camera.c` | `CONFIG_CAM_SHUTTER` |  |
| `cam_vblank` | K | `hakios.camera.c`, `hakios.thyme_camera.c` | `CONFIG_CAM_VBLANK` |  |

## Touch and buttons (22)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `buttons` | K | `hakios.buttons.c`, `hakios.thyme_keys.c` | `CONFIG_BUTTONS` |  |
| `buttons_steps` | K | `hakios.buttons.c` | `CONFIG_BUTTONS_STEPS` |  |
| `cdsp` | K | `hakios.thyme_keys.c` | `CONFIG_CDSP` |  |
| `epoch` | K | `GenericARMPE.cpp`, `hakios.thyme_keys.c` |  | xl (the host's clock) |
| `fp` | K | `hakios.thyme_keys.c` | `CONFIG_FP` |  |
| `loader_return_after` | KL | `hakios.thyme_keys.c`, `loader.c`, `loader_return.c` |  | xl (XL_SECS) |
| `press_power` | K | `hakios.buttons.c`, `hakios.thyme_keys.c` | `CONFIG_PRESS_POWER` |  |
| `press_power_gap` | K | `hakios.thyme_keys.c` | `CONFIG_PRESS_POWER_GAP` |  |
| `press_power_ms` | K | `hakios.buttons.c`, `hakios.thyme_keys.c` | `CONFIG_PRESS_POWER_MS` |  |
| `touch_flip` | K | `hakios.goodix.c` | `CONFIG_TOUCH_FLIP` |  |
| `touch_i2c_us` | K | `hakios.thyme_touch.c` | `CONFIG_TOUCH_I2C_US` |  |
| `touch_poll_us` | K | `hakios.goodix.c` | `CONFIG_TOUCH_POLL_US` |  |
| `touch_rate` | K | `hakios.goodix.c` | `CONFIG_TOUCH_RATE` |  |
| `touch_raw` | K | `hakios.thyme_touch.c` | `CONFIG_TOUCH_RAW` |  |
| `touch_spi_hz` | K | `hakios.goodix.c` | `CONFIG_TOUCH_SPI_HZ` |  |
| `touchscreen` | K | `hakios.buttons.c`, `hakios.goodix.c`, `hakios.thyme_touch.c` | `CONFIG_TOUCHSCREEN` |  |
| `umi_keys` | K | `hakios.thyme_keys.c` | `CONFIG_UMI_KEYS` |  |
| `umi_touch` | K | `hakios.thyme_touch.c` | `CONFIG_UMI_TOUCH` |  |
| `umifts_scan` | K | `hakios.thyme_touch.c` | `CONFIG_UMIFTS_SCAN` |  |
| `venus` | K | `hakios.thyme_keys.c` | `CONFIG_VENUS` |  |
| `virtio_input` | K | `hakios.virtio_input.c` | `CONFIG_VIRTIO_INPUT` |  |
| `wdt` | KL | `hakios.thyme_keys.c`, `loader.c` | `CONFIG_WDT` |  |

## Storage and APFS (45)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `apfs_cheap` | K | `apfs_vfsops.c` | `CONFIG_APFS_CHEAP` |  |
| `apfs_check` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CHECK` |  |
| `apfs_chunk` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CHUNK` |  |
| `apfs_contents` | K | `hakios.apfs_check.c` | `CONFIG_APFS_CONTENTS` |  |
| `apfs_depth` | K | `hakios.apfs_check.c` | `CONFIG_APFS_DEPTH` |  |
| `apfs_dev` | K | `hakios.apfs_check.c` | `CONFIG_APFS_DEV` |  |
| `apfs_hash` | K | `hakios.apfs_check.c` | `CONFIG_APFS_HASH` |  |
| `apfs_max` | K | `hakios.apfs_check.c` | `CONFIG_APFS_MAX` |  |
| `apfs_meta_cluster` | K | `apfs_vfsops.c` | `CONFIG_APFS_META_CLUSTER` |  |
| `apfs_mnt` | K | `hakios.apfs_check.c` | `CONFIG_APFS_MNT` |  |
| `apfs_par` | K | `apfs_vfsops.c` | `CONFIG_APFS_PAR` |  |
| `apfs_root_c` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROOT_C` |  |
| `apfs_root_v` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROOT_V` |  |
| `apfs_round` | K | `apfs_vfsops.c` | `CONFIG_APFS_ROUND` |  |
| `apfs_skip` | K | `hakios.apfs_check.c` | `CONFIG_APFS_SKIP` |  |
| `apfs_sparse` | K | `hakios.sparse.c` | `CONFIG_APFS_SPARSE` |  |
| `apfs_store_len` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_LEN` |  |
| `apfs_store_note` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_NOTE` |  |
| `apfs_store_seed` | K | `hakios.apfs_check.c` | `CONFIG_APFS_STORE_SEED` |  |
| `apfs_subtree` | K | `hakios.apfs_check.c` | `CONFIG_APFS_SUBTREE` |  |
| `apfs_threads` | K | `hakios.apfs_check.c` | `CONFIG_APFS_THREADS` |  |
| `apfs_ubc_read` | K | `apfs_vfsops.c` | `CONFIG_APFS_UBC_READ` |  |
| `apfs_volume` | K | `hakios.apfs_check.c` | `CONFIG_APFS_VOLUME` |  |
| `apfs_volume_at` | K | `hakios.apfs_check.c` | `CONFIG_APFS_VOLUME_AT` |  |
| `apfs_walkers` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WALKERS` |  |
| `apfs_write_at` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_AT` |  |
| `apfs_write_byte` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_BYTE` |  |
| `apfs_write_len` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_LEN` |  |
| `apfs_write_path` | K | `hakios.apfs_check.c` | `CONFIG_APFS_WRITE_PATH` |  |
| `mdm_dump` | K | `hakios.ufs.c` | `CONFIG_MDM_DUMP` |  |
| `ufs_bench` | K | `hakios.ufs.c` | `CONFIG_UFS_BENCH` |  |
| `ufs_check` | K | `hakios.ufs.c` | `CONFIG_UFS_CHECK` |  |
| `ufs_native` | KL | `hakios.ufs.c`, `loader.c` | `CONFIG_UFS_NATIVE` |  |
| `ufs_native_bench` | K | `hakios.ufs.c` | `CONFIG_UFS_NATIVE_BENCH` |  |
| `ufs_native_buffer` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_BUFFER` |  |
| `ufs_native_check` | K | `hakios.ufs.c` | `CONFIG_UFS_NATIVE_CHECK` |  |
| `ufs_native_hang` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_HANG` |  |
| `ufs_native_leave` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_LEAVE` |  |
| `ufs_native_slots` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_SLOTS` |  |
| `ufs_native_spin` | K | `hakios.ufshc.c` | `CONFIG_UFS_NATIVE_SPIN` |  |
| `ufs_native_write` | K | `hakios.ufs.c` | `CONFIG_UFS_NATIVE_WRITE` |  |
| `ufs_shared_pa` | K | `hakios.ufs.c` |  | the loader (the address of its block-service page) |
| `ufs_write` | KL | `hakios.ufs.c`, `loader.c` | `CONFIG_UFS_WRITE` |  |
| `var_save_ms` | K | `hakios.ufs.c` | `CONFIG_VAR_SAVE_MS` |  |
| `virtio_blk` | K | `hakios.virtio_blk.c` | `CONFIG_VIRTIO_BLK` |  |

## Network (4)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `net_dhcp` | K | `hakios.net.c` | `CONFIG_NET_DHCP` |  |
| `net_names` | K | `hakios.net.c` | `CONFIG_NET_NAMES` |  |
| `net_trace` | K | `hakios.net.c` | `CONFIG_NET_TRACE` |  |
| `virtio_net` | K | `hakios.virtio_net.c` | `CONFIG_VIRTIO_NET` |  |

## Haptics and torch (9)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `haptic` | K | `hakios.haptic.c`, `hakios.thyme_haptic.c` | `CONFIG_HAPTIC` |  |
| `haptic_effect` | K | `hakios.haptic.c`, `hakios.thyme_haptic.c` | `CONFIG_HAPTIC_EFFECT` |  |
| `haptic_f0_probe` | K | `hakios.thyme_haptic.c` | `CONFIG_HAPTIC_F0_PROBE` |  |
| `haptic_f0_trace` | K | `hakios.thyme_haptic.c` | `CONFIG_HAPTIC_F0_TRACE` |  |
| `haptic_gain` | K | `hakios.thyme_haptic.c` | `CONFIG_HAPTIC_GAIN` |  |
| `torch` | KL | `hakios.thyme_torch.c`, `hakios.torch.c`, `loader.c` | `CONFIG_TORCH` |  |
| `torch_max_s` | K | `hakios.thyme_torch.c`, `hakios.torch.c` | `CONFIG_TORCH_MAX_S` |  |
| `torch_secs` | K | `hakios.thyme_torch.c`, `hakios.torch.c` | `CONFIG_TORCH_SECS` |  |
| `umi_haptic` | K | `hakios.thyme_haptic.c` | `CONFIG_UMI_HAPTIC` |  |

## Chip, thermal and PMIC (29)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `cpu_boost` | K | `hakios.thyme_cpufreq.c` | `CONFIG_CPU_BOOST` |  |
| `cpufreq` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_CPUFREQ` |  |
| `cpufreq_dvfs` | K | `hakios.thyme_cpufreq.c` | `CONFIG_CPUFREQ_DVFS` |  |
| `cpufreq_startup` | K | `hakios.thyme_cpufreq.c` | `CONFIG_CPUFREQ_STARTUP` |  |
| `cpuload` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_CPULOAD` |  |
| `ddr` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_DDR` |  |
| `ddr_rest` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_DDR_REST` |  |
| `ddr_vote` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_DDR_VOTE` |  |
| `membench` | K | `hakios.cpufreq.c`, `hakios.thyme_cpufreq.c` | `CONFIG_MEMBENCH` |  |
| `pmic` | K | `hakios.pmic.c` | `CONFIG_PMIC` |  |
| `pmic_charge` | K | `hakios.pmic.c` | `CONFIG_PMIC_CHARGE` |  |
| `pmic_charger` | K | `hakios.pmic.c` | `CONFIG_PMIC_CHARGER` |  |
| `pmic_fg` | K | `hakios.pmic.c` | `CONFIG_PMIC_FG` |  |
| `pmic_list` | K | `hakios.pmic.c` | `CONFIG_PMIC_LIST` |  |
| `pmic_modem_pon` | K | `hakios.pmic.c` | `CONFIG_PMIC_MODEM_PON` |  |
| `pmic_modem_pon_sid` | K | `hakios.pmic.c` | `CONFIG_PMIC_MODEM_PON_SID` |  |
| `power_trace` | K | `hakios.thyme_thermal.c` | `CONFIG_POWER_TRACE` |  |
| `psci_pc` | K | `hakios.thyme_board.c` | `CONFIG_PSCI_PC` |  |
| `psci_wfi` | K | `hakios.thyme_board.c` | `CONFIG_PSCI_WFI` |  |
| `soc_smem_size` | K | `hakios.socinfo.c` | `CONFIG_SOC_SMEM_SIZE` |  |
| `socinfo` | K | `hakios.socinfo.c` | `CONFIG_SOCINFO` |  |
| `thermal` | K | `hakios.thermal.c`, `hakios.thyme_thermal.c` | `CONFIG_THERMAL` |  |
| `thermal_battery_stop` | K | `hakios.thyme_thermal.c` | `CONFIG_THERMAL_BATTERY_STOP` |  |
| `thermal_log` | K | `hakios.thermal.c` | `CONFIG_THERMAL_LOG` |  |
| `thermal_poll` | K | `hakios.thermal.c` | `CONFIG_THERMAL_POLL` |  |
| `thermal_rise_stop` | K | `hakios.thyme_thermal.c` | `CONFIG_THERMAL_RISE_STOP` |  |
| `thermal_stop` | K | `hakios.thermal.c`, `hakios.thyme_thermal.c` | `CONFIG_THERMAL_STOP` |  |
| `thermal_tm0` | K | `hakios.thermal.c` | `CONFIG_THERMAL_TM0` |  |
| `thermal_tm1` | K | `hakios.thermal.c` | `CONFIG_THERMAL_TM1` |  |

## CPU, memory and boot (19)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `applog` | K | `(patch)` | `CONFIG_APPLOG` |  |
| `applog_name` | K | `(patch)` | `CONFIG_APPLOG_NAME` |  |
| `bootcpu` | KL | `loader.c`, `loader_return.c` | `CONFIG_BOOTCPU` |  |
| `hdb_usb_log` | K | `(patch)` | `CONFIG_HDB_USB_LOG` |  |
| `hv_wdt_pet` | K | `loader_return.c` |  | the loader, when it has armed the watchdog (the runner also passes it) |
| `machine_name` | K | `GenericARMPE.cpp` | `CONFIG_MACHINE_NAME` |  |
| `rd` | KL | `(patch)`, `loader.c` | `CONFIG_RD` |  |
| `regtrace` | K | `(patch)` | `CONFIG_REGTRACE` |  |
| `return_cpu` | K | `loader_return.c` | `CONFIG_RETURN_CPU` |  |
| `return_panic` | K | `loader_return.c` | `CONFIG_RETURN_PANIC` |  |
| `sched_equal_quantum` | K | `(patch)` | `CONFIG_SCHED_EQUAL_QUANTUM` |  |
| `small_cores` | K | `(patch)` | `CONFIG_SMALL_CORES` |  |
| `small_cores_after` | K | `GenericARMPE.cpp` | `CONFIG_SMALL_CORES_AFTER` |  |
| `startup_syscalls` | K | `(patch)` | `CONFIG_STARTUP_SYSCALLS` |  |
| `syssleep` | K | `(patch)` | `CONFIG_SYSSLEEP` |  |
| `systrace` | K | `(patch)`, `user_exception_trace.c` | `CONFIG_SYSTRACE` |  |
| `systrace_name` | K | `(patch)` | `CONFIG_SYSTRACE_NAME` |  |
| `turnstile_batch` | K | `(patch)` | `CONFIG_TURNSTILE_BATCH` |  |
| `xpcproxy_idversion` | K | `(patch)` | `CONFIG_XPCPROXY_IDVERSION` |  |

## Debugging (6)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `ustacks` | K | `user_exception_trace.c` | `CONFIG_USTACKS` |  |
| `ustacks_at` | K | `user_exception_trace.c` | `CONFIG_USTACKS_AT` |  |
| `ustacks_count` | K | `user_exception_trace.c` | `CONFIG_USTACKS_COUNT` |  |
| `ustacks_ms` | K | `user_exception_trace.c` | `CONFIG_USTACKS_MS` |  |
| `ustacks_threads` | K | `user_exception_trace.c` | `CONFIG_USTACKS_THREADS` |  |
| `ustacks_tname` | K | `user_exception_trace.c` | `CONFIG_USTACKS_TNAME` |  |

## Loader (10)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `apss_wdt_boot` | L | `loader.c` | `CONFIG_APSS_WDT_BOOT` |  |
| `cpu0_reset_after` | L | `loader.c` | `CONFIG_CPU0_RESET_AFTER` |  |
| `cpumask` | L | `loader.c` | `CONFIG_CPUMASK` |  |
| `cpus` | L | `loader.c` | `CONFIG_CPUS` |  |
| `gamut` | L | `loader.c` | `CONFIG_GAMUT` |  |
| `pcie2_cc` | KL | `hakios.thyme_pcie2.c`, `loader.c` | `CONFIG_PCIE2_CC` |  |
| `pcie2_mhi` | KL | `hakios.thyme_pcie2.c`, `loader.c` | `CONFIG_PCIE2_MHI` |  |
| `serial` | L | `loader.c` | `CONFIG_SERIAL` |  |
| `ufs` | L | `loader.c` | `CONFIG_UFS` |  |
| `ufs_probe` | L | `loader.c` | `CONFIG_UFS_PROBE` |  |

## User space (166)

| Argument | Layer | Read by | Configuration | Set by |
|---|---|---|---|---|
| `_pcie2_call` | K | `hakios.thyme_pcie2.c` | `CONFIG__PCIE2_CALL` |  |
| `_pcie2_calltype` | K | `hakios.thyme_pcie2.c` | `CONFIG__PCIE2_CALLTYPE` |  |
| `anim_max` | U | `inject_hfr.c` | `CONFIG_ANIM_MAX` |  |
| `appprof` | U | `inject_app.c` | `CONFIG_APPPROF` |  |
| `appprof_secs` | U | `inject_app.c` | `CONFIG_APPPROF_SECS` |  |
| `autounlock` | U | `inject_sb.c` | `CONFIG_AUTOUNLOCK` |  |
| `bt_again` | K | `hakios.bt.c` | `CONFIG_BT_AGAIN` |  |
| `ca_metallib` | U | `inject.c` | `CONFIG_CA_METALLIB` |  |
| `ca_prof` | U | `HakiosMetalCA.m` | `CONFIG_CA_PROF` |  |
| `ca_vbl` | U | `inject.c` | `CONFIG_CA_VBL` |  |
| `caenv` | U | `inject.c`, `inject_sb.c` | `CONFIG_CAENV` |  |
| `cam_dump` | K | `hakios.thyme_camera.c` | `CONFIG_CAM_DUMP` |  |
| `cam_focus` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_FOCUS` |  |
| `cam_frame_lines` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_FRAME_LINES` |  |
| `cam_frame_min` | K | `hakios.thyme_camera.c` | `CONFIG_CAM_FRAME_MIN` |  |
| `cam_front_frame_min` | K | `hakios.thyme_camera.c` | `CONFIG_CAM_FRONT_FRAME_MIN` |  |
| `cam_front_hold` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_FRONT_HOLD` |  |
| `cam_front_lite0` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_FRONT_LITE0` |  |
| `cam_gain2` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_GAIN2` |  |
| `cam_ois_probe` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_OIS_PROBE` |  |
| `cam_real` | K | `hakios.thyme_camera.c` | `CONFIG_CAM_REAL` |  |
| `cam_shutter2` | K | `hakios.thyme_umi_camera.c` | `CONFIG_CAM_SHUTTER2` |  |
| `cc_fade` | U | `inject_sb.c` | `CONFIG_CC_FADE` |  |
| `diag_mask` | K | `hakios.thyme_slpi.c` | `CONFIG_DIAG_MASK` |  |
| `fastrpc_assign` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ASSIGN` |  |
| `fastrpc_attach0` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH0` |  |
| `fastrpc_attach_client` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH_CLIENT` |  |
| `fastrpc_attach_delay` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH_DELAY` |  |
| `fastrpc_attach_late` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH_LATE` |  |
| `fastrpc_attach_mid` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH_MID` |  |
| `fastrpc_attach_tid` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_ATTACH_TID` |  |
| `fastrpc_bare` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_BARE` |  |
| `fastrpc_call` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CALL` |  |
| `fastrpc_client` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CLIENT` |  |
| `fastrpc_close` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CLOSE` |  |
| `fastrpc_create` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CREATE` |  |
| `fastrpc_create_pd` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CREATE_PD` |  |
| `fastrpc_create_probe` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_CREATE_PROBE` |  |
| `fastrpc_debug` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_DEBUG` |  |
| `fastrpc_delay` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_DELAY` |  |
| `fastrpc_early` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_EARLY` |  |
| `fastrpc_grow_after` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_GROW_AFTER` |  |
| `fastrpc_grow_ddr` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_GROW_DDR` |  |
| `fastrpc_grow_kb` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_GROW_KB` |  |
| `fastrpc_heap_mb` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_HEAP_MB` |  |
| `fastrpc_heap_smem` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_HEAP_SMEM` |  |
| `fastrpc_lhandle` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_LHANDLE` |  |
| `fastrpc_listener1` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_LISTENER1` |  |
| `fastrpc_listener_tid` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_LISTENER_TID` |  |
| `fastrpc_open_after` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_OPEN_AFTER` |  |
| `fastrpc_open_async` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_OPEN_ASYNC` |  |
| `fastrpc_open_pd` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_OPEN_PD` |  |
| `fastrpc_open_registry` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_OPEN_REGISTRY` |  |
| `fastrpc_open_wait` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_OPEN_WAIT` |  |
| `fastrpc_pd` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_PD` |  |
| `fastrpc_phone` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_PHONE` |  |
| `fastrpc_restart` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_RESTART` |  |
| `fastrpc_smmu` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_SMMU` |  |
| `fastrpc_static_open` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_STATIC_OPEN` |  |
| `fastrpc_tid` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_TID` |  |
| `fastrpc_wait` | K | `hakios.thyme_slpi.c` | `CONFIG_FASTRPC_WAIT` |  |
| `gl` | U | `inject.c`, `inject_sb.c` | `CONFIG_GL` |  |
| `glcompile` | U | `inject.c` | `CONFIG_GLCOMPILE` |  |
| `glno` | U | `inject.c` | `CONFIG_GLNO` |  |
| `glsb3` | U | `inject.c` | `CONFIG_GLSB3` |  |
| `glyes` | U | `inject.c` | `CONFIG_GLYES` |  |
| `m2v_utrace` | U | `HakiosMetalCA.m` | `CONFIG_M2V_UTRACE` |  |
| `metal_all` | U | `HakiosMetalCA.m` | `CONFIG_METAL_ALL` |  |
| `metal_apps` | U | `HakiosMetalCA.m` | `CONFIG_METAL_APPS` |  |
| `metal_defer` | U | `HakiosMetalCA.m` | `CONFIG_METAL_DEFER` |  |
| `metal_dump` | U | `HakiosMetalCA.m` | `CONFIG_METAL_DUMP` |  |
| `metal_fps` | U | `HakiosMetalCA.m` | `CONFIG_METAL_FPS` |  |
| `metal_gmem` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM` |  |
| `metal_gmem_draws` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM_DRAWS` |  |
| `metal_gmem_off` | U | `HakiosMetalCA.m` | `CONFIG_METAL_GMEM_OFF` |  |
| `metal_luma_boost` | U | `HakiosMetalCA.m` | `CONFIG_METAL_LUMA_BOOST` |  |
| `metal_m2v` | U | `HakiosMetalCA.m` | `CONFIG_METAL_M2V` |  |
| `metal_skip` | U | `HakiosMetalCA.m` | `CONFIG_METAL_SKIP` |  |
| `metal_trace` | U | `HakiosMetalCA.m` | `CONFIG_METAL_TRACE` |  |
| `metal_watch` | U | `inject.c` | `CONFIG_METAL_WATCH` |  |
| `pcie2_addr` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_ADDR` |  |
| `pcie2_aspm` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_ASPM` |  |
| `pcie2_bhi` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_BHI` |  |
| `pcie2_bhi_bad` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_BHI_BAD` |  |
| `pcie2_cardsub` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_CARDSUB` |  |
| `pcie2_dsds_probe` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_DSDS_PROBE` |  |
| `pcie2_eetrace` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_EETRACE` |  |
| `pcie2_exid` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_EXID` |  |
| `pcie2_img` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMG` |  |
| `pcie2_imgsz` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMGSZ` |  |
| `pcie2_ims_f0v4` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMS_F0V4` |  |
| `pcie2_ims_v4` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMS_V4` |  |
| `pcie2_imsdcm_ask_family` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMSDCM_ASK_FAMILY` |  |
| `pcie2_imsdcm_keep_ask` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMSDCM_KEEP_ASK` |  |
| `pcie2_imsdcm_nobind` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IMSDCM_NOBIND` |  |
| `pcie2_inb` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_INB` |  |
| `pcie2_iova` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_IOVA` |  |
| `pcie2_keep` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_KEEP` |  |
| `pcie2_mhiraw` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_MHIRAW` |  |
| `pcie2_msi` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_MSI` |  |
| `pcie2_no_sms` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_NO_SMS` |  |
| `pcie2_nr` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_NR` |  |
| `pcie2_pdc_cmcc` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_PDC_CMCC` |  |
| `pcie2_pdc_keep` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_PDC_KEEP` |  |
| `pcie2_perst` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_PERST` |  |
| `pcie2_perst_early` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_PERST_EARLY` |  |
| `pcie2_pon_late` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_PON_LATE` |  |
| `pcie2_power` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_POWER` |  |
| `pcie2_reset` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_RESET` |  |
| `pcie2_sid` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_SID` |  |
| `pcie2_survey` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_SURVEY` |  |
| `pcie2_test` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_TEST` |  |
| `pcie2_txdb` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_TXDB` |  |
| `pcie2_uiswitch` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_UISWITCH` |  |
| `pcie2_win_base` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_WIN_BASE` |  |
| `pcie2_win_stop` | K | `hakios.thyme_pcie2.c` | `CONFIG_PCIE2_WIN_STOP` |  |
| `root_apfs` | U | `init.c` | `CONFIG_ROOT_APFS` |  |
| `sb_delay` | U | `inject_sb.c` |  | xl (XL_SB_DELAY) |
| `sensor_dyn` | U | `inject.c` | `CONFIG_SENSOR_DYN` |  |
| `servreg` | K | `hakios.thyme_slpi.c` | `CONFIG_SERVREG` |  |
| `slpi` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI` |  |
| `slpi_again` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_AGAIN` |  |
| `slpi_apr_wait` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_APR_WAIT` |  |
| `slpi_delay` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_DELAY` |  |
| `slpi_dump_hex` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_DUMP_HEX` |  |
| `slpi_dump_item` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_DUMP_ITEM` |  |
| `slpi_heap_pa` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_HEAP_PA` |  |
| `slpi_heap_size` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_HEAP_SIZE` |  |
| `slpi_keep` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_KEEP` |  |
| `slpi_listen` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_LISTEN` |  |
| `slpi_new` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_NEW` |  |
| `slpi_pause` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_PAUSE` |  |
| `slpi_phase` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_PHASE` |  |
| `slpi_return` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_RETURN` |  |
| `slpi_sleep` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_SLEEP` |  |
| `slpi_sleep_value` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_SLEEP_VALUE` |  |
| `slpi_smem_dump` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_SMEM_DUMP` |  |
| `slpi_step` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_STEP` |  |
| `slpi_wait` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_WAIT` |  |
| `slpi_watch_item` | K | `hakios.thyme_slpi.c` | `CONFIG_SLPI_WATCH_ITEM` |  |
| `sns` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS` |  |
| `sns_accel_direct` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_ACCEL_DIRECT` |  |
| `sns_ask_name` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_ASK_NAME` |  |
| `sns_client_probe` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_CLIENT_PROBE` |  |
| `sns_client_tries` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_CLIENT_TRIES` |  |
| `sns_gyro_direct` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_GYRO_DIRECT` |  |
| `sns_quiet` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_QUIET` |  |
| `sns_raw` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_RAW` |  |
| `sns_registry_client` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_REGISTRY_CLIENT` |  |
| `sns_registry_probe` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_REGISTRY_PROBE` |  |
| `sns_registry_upload` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_REGISTRY_UPLOAD` |  |
| `sns_registry_write` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_REGISTRY_WRITE` |  |
| `sns_start_delay` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_START_DELAY` |  |
| `sns_upload_rounds` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_UPLOAD_ROUNDS` |  |
| `sns_write_tries` | K | `hakios.thyme_slpi.c` | `CONFIG_SNS_WRITE_TRIES` |  |
| `switcher_wallpaper` | U | `inject_sb.c` | `CONFIG_SWITCHER_WALLPAPER` |  |
| `thermal_hid` | U | `inject.c` | `CONFIG_THERMAL_HID` |  |
| `tu_debug` | U | `HakiosMetalCA.m` | `CONFIG_TU_DEBUG` |  |
| `ui_lite` | U | `inject_sb.c` | `CONFIG_UI_LITE` |  |
| `umi_rtpok` | K | `hakios.thyme_baseband.cpp` | `CONFIG_UMI_RTPOK` |  |
| `umi_vops` | K | `hakios.thyme_baseband.cpp` | `CONFIG_UMI_VOPS` |  |
| `usb_gadget` | K | `hakios.thyme_usb.c` | `CONFIG_USB_GADGET` |  |
| `var_hfs` | U | `init.c` | `CONFIG_VAR_HFS` |  |
| `var_store` | U | `init.c` | `CONFIG_VAR_STORE` |  |
| `wallpaper_cache` | U | `inject_sb.c` | `CONFIG_WALLPAPER_CACHE` |  |
| `wallpaper_freeze` | U | `inject_sb.c` | `CONFIG_WALLPAPER_FREEZE` |  |
