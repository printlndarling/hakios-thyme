#!/bin/bash
# Build the user-space side of the bring-up.
#
#   hello            one raw-syscall program; as a RAM disk on its own it boots through mockfs
#   root.apfs        the small image: our init and test programs, etc/rc, and the launchd jobs
#                    (LaunchDaemons/), an APFS container (../tools/apfs/mkapfs.py). It travels in
#                    the payload next to the kernel (the second RAM disk, /dev/md1) and is mounted
#                    on /redwood. Rebuilt every time.
#                      RC=<file>    etc/rc: rc.launchd (default) hands process 1 to the Darwin launchd
#                                   after init's checks; rc.darwin runs a few Darwin programs and halts
#                      JOBS="..."   labels of the stock Darwin launchd jobs to load (default: DARWIN_JOBS)
#                      REST=1       ... and the rest of them, started only when asked for (see mkjobs.py)
#                      WIFID=0      without wifid, Darwin's Wi-Fi daemon, which is in by default (see below)
#                      OSLOG="..."  labels of the jobs whose os_log output goes to the console ("all": every
#                                   one of JOBS; default: only the window server, which says little)
#                      INJECT="..." the programs started with a library of ours, "LIBRARY NAME..." per line
#                                   (default: src/inject.c in backboardd, src/inject_sb.c in SpringBoard,
#                                   src/inject_media.c in mediaserverd);
#                                   init hands the list to the kernel (etc/inject.conf -> sysctl kern.exec_inject)
#                      EXTRA="..."  more programs for /redwood/bin (files on this machine): one-off
#                                   diagnostics, which a file given as RC_JOBS can then run
#                      EXTRA_SHARE="..." directories on this machine to copy whole into /redwood/share,
#                                   each under its own name: the data a one-off diagnostic reads, when it
#                                   needs more than a program (tools/air/intrincheck.py --emit writes such
#                                   a directory). This goes into the boot volume, which every recipe
#                                   carries and which the flash recipe puts in RAM, so its size is paid
#                                   for at every boot -- a few megabytes, not more
#                      RC_JOBS=<file> what the job com.hakios.demo runs: rc.jobs (default), or
#                                   rc.jobs.unlock, which also swipes the lock screen away (for the phone,
#                                   where nothing else can touch the screen yet).
#                                   rc.jobs.ssh enables key-only LAN debugging for the peer from
#                                   tools/hdb.py prepare. HDB_STATE can override ../ssh/hdb.
#                                   rc.jobs.power is a RAM-only scene that starts WLAN association
#                                   and the HDB waiter before the desktop handoff.
#                                   A job list cannot assume a shell. Darwin 16.5's own root has none at all
#                                   -- /bin is df and ps, and nothing else -- so a line beginning /bin/sh
#                                   fails with "No such file or directory" and status 127 on a flash-root
#                                   boot. The /var/jb/bin/sh that rc.jobs.jb and rc.jobs.sileo run is the
#                                   package manager's prefix, which only a JB=1 image carries. And init
#                                   runs these lines itself (src/init.c, run_command): words split on
#                                   blanks, no quoting, no variable assignment, no redirection beyond a
#                                   trailing ">> FILE" and "&". So a program that needs a value passed to
#                                   it needs an option for it, not an environment variable -- which is why
#                                   air_run grew --buffer.
#                      GL=1         with an OpenGL ES implementation for the window server: Mesa
#                                   (tools/mk-mesa.sh fetches and builds it) behind src/eagl.c, as
#                                   lib/libOSMesa.8.dylib (15 MB) and lib/libhakios.gl.dylib. Where the
#                                   kernel has started the phone's GPU, CoreAnimation then draws with its
#                                   OpenGL ES renderer, by that GPU (boot-arg gpu=1); anywhere else -- QEMU,
#                                   no boot-arg, no firmware in ../fw-gpu -- the library is not even loaded
#                                   and nothing changes (src/inject.c, opengl_es()).
#                                   GL=test: only the library and bin/gl_test (a triangle, src/gl_test.c;
#                                   RC_JOBS=rc.jobs.gltest runs it); the window server stays as it is.
#                      TURNIP=1     with Turnip, Mesa's Vulkan driver for the Adreno (tools/mk-turnip.sh), as
#                                   lib/libvulkan_freedreno.dylib (11 MB), and bin/vk_test, which runs it once round
#                                   (src/vk_test.c; RC_JOBS=rc.jobs.vktest): the first piece of a Metal on Vulkan
#                      M2V=1        (with TURNIP=1) and UniXNU's Metal on Vulkan (tools/mk-m2v.sh: AdrenoMetal's
#                                   frontend over metal2vulkan), in bin/m2v_test, which opens it as a Metal device
#                                   and draws (src/m2v_test.m; RC_JOBS=rc.jobs.m2vtest)
#                      ADSP=1       with the audio DSP's firmware from ../fw-audio (about 20 MB uncompressed).
#                                   For RAM boot it goes in root.apfs, whose payload may exceed the loader's limit
#                                   with GL=1. The usual adsp=1 RAM boot can take the firmware from system.apfs.
#                                   FLASHBOOT=1 stages the DSP image once in the Boot container and keeps the
#                                   calibration and speaker protection files in root.apfs.
#                      MODEM=1      stage checked local MPSS firmware from ../fw-modem in system.apfs /fw.
#                                   This does not start the modem; the XNU MPSS driver is still required.
#                      SDX55=1      stage the SDX55M's boot images (../fw-modem-sdx55m: qdsp6sw.mbn, the 84 MB AMSS,
#                                   and the rest of its Sahara set) in system.apfs /fw/modem, where the PCIe2 driver's
#                                   Sahara server reads them (pcie2_mhi=1, devices/thyme/drivers/modem/
#                                   hakios.thyme_pcie2.c); root.apfs keeps only the sbl1.mbn that the BHI load needs.
#   system.apfs      the system image, the root filesystem (the resident RAM disk, /dev/md0), an
#                    APFS container: the part of Darwin userland 16.5 chosen by ../sysimage/select-system.py at
#                    its real paths, the dyld shared cache, and src/stage0.c as /sbin/launchd (the
#                    real one is /sbin/launchd.darwin). 2.5 GB; upload once per loader session with
#                    `xl ramdisk userland/system.apfs`. Rebuilt when missing, when its inputs
#                    (stage0, the manifest, the cryptex files) are newer, or with SYSTEM=1 (after
#                    changing the recipe below).
#   flashboot.apfs   FLASHBOOT=1: the RAM part of a boot whose root is the Darwin volume on the phone's
#                    flash (see below); with CRYPTEXES=flash the boot volume alone, the cryptexes being
#                    on the flash. FLASHBOOT=1 also decides what goes into root.apfs: the job list is
#                    then made for the whole Darwin volume (mkjobs.py --root-volume), so it holds daemons
#                    -- fairplayd, identityservicesd, passd ... -- that the system image has not got.
#                    That root.apfs is for a flash boot; a RAM boot wants one built without FLASHBOOT=1,
#                    or launchd will fail to start those few when something asks for them.
#
#   PREBUILT=1       do not compile anything: take our programs from ../prebuilt/userland (this is also
#                    what happens when the cross toolchain is not set up, see ../xnu-deps/setup.sh);
#                    the images are then made of them and of the Darwin files alone (python3)
#   CHECK=1          check every image (every container) as it is made: apfsck has to find it clean and
#                    the kernel's apfs_lib has to read every volume back as the directory it was made of
#                    (../tools/apfs/check-image.sh; the system image takes a few minutes more)
set -e
umask 022
# a copy of a tree that shares its files' data: hard links (Linux), clones of the files (macOS's APFS, whose cp has no -l)
linkcopy() { if [ "$(uname)" = Darwin ]; then cp -cRp "$1" "$2"; else cp -al "$1" "$2"; fi; }
cd "$(dirname "$(readlink -f "$0")")"
source ../tools/scripts/xnu-env.sh
if [ -z "$PREBUILT" ] && ! command -v ld64 >/dev/null; then PREBUILT=1; fi
power_scene=
if [ "${RC_JOBS##*/}" = rc.jobs.power ]; then
	if [ -n "$FLASHBOOT" ]; then
		echo "build.sh: rc.jobs.power requires a RAM-root build" >&2
		exit 1
	fi
	power_scene=1
	RC=rc.launchd-power
fi

hdb_state=
if [ "${RC_JOBS##*/}" = rc.jobs.ssh ] || [ -n "$power_scene" ]; then
	hdb_state=${HDB_STATE:-../ssh/hdb}
	if [ -n "$SHARE" ] || [ -n "$PREBUILT" ]; then
		echo "build.sh: the HDB scene requires a local compile with SHARE unset" >&2
		exit 1
	fi
	for f in peer authorized_keys host_key; do
		if [ ! -s "$hdb_state/$f" ]; then
			echo "build.sh: missing $hdb_state/$f (run tools/hdb.py prepare)" >&2
			exit 1
		fi
	done
	# Preserve on-device access for system jobs running as mobile or service accounts.
	umask 022
fi

if [ -z "${LDID:-}" ] && [ -x "$THEOS/toolchain/linux/iphone/bin/ldid" ]; then
	LDID=$THEOS/toolchain/linux/iphone/bin/ldid
fi

CC="xnu-clang -arch arm64 -Os -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -Wall -Wextra"
LD="-Wl,-e,_start -Wl,-pagezero_size,0x100000000"
DYN="xnu-clang -arch arm64 -isysroot ${THEOS:-$HOME/theos}/sdks/iPhoneOS16.5.sdk -O1"
DARWIN=../tools/sysimage
CACHE=$DARWIN/20F66__iPhone10,3_6
flashboot_available=
if [ -n "$FLASHBOOT" ] && [ -f "$CACHE/dyld_shared_cache_arm64" ]; then
	flashboot_available=1
fi
# sysimage/rootfs and sysimage/cryptex must be this copy's own directories of hard links, the way
# tools/new-workspace.sh makes them. A symlink to another copy's tree makes sysroot a symlink too, because
# cp -a does not follow one, and then every rm -rf and mv below edits the shared extraction in place. That
# happened on 19 October 2026: 491 LaunchDaemons, NanoLaunchDaemons, LaunchAngels, xpc/launchd.plist and
# private/var went out of the main copy's tree, and only the hard links in the other copies still held them.
for d in rootfs cryptex cryptex-app; do
	[ -L $DARWIN/$d ] || continue
	echo "build.sh: sysimage/$d is a symlink to $(readlink $DARWIN/$d)" >&2
	echo "build.sh: it has to be a directory of this copy's own: rm it and cp -al the original over," >&2
	echo "build.sh: as tools/new-workspace.sh does. Building against a link damages the shared tree." >&2
	exit 1
done
# The stock Darwin jobs given to launchd, roughly in the order they were brought up.
DARWIN_JOBS=${JOBS-"
	com.apple.notifyd com.apple.cfprefsd.xpc.daemon com.apple.cfprefsd.xpc.daemon.system com.apple.logd
	com.apple.syslogd com.apple.distnoted.xpc.daemon com.apple.diagnosticd com.apple.fseventsd
	com.apple.containermanagerd com.apple.containermanagerd.system com.apple.runningboardd
	com.apple.backboardd com.apple.mobile.usermanagerd com.apple.mobilegestalt.xpc com.apple.lsd
	com.apple.mobile.keybagd com.apple.powerd com.apple.analyticsd com.apple.logd_helper
	com.apple.iconservices.iconservicesagent com.apple.pluginkit.pkd
	com.apple.SpringBoard
"}
# Darwin's own Wi-Fi daemon, for Settings to have a Wi-Fi to show: the kernel answers it in
# drivers/wifi/hakios.apple80211.c. With the radio (wifi=1) Settings then shows Wi-Fi on, the network joined and the
# networks the radio hears. NOT FINISHED: a network cannot be joined from Settings yet.
# It is in by default now, because it costs nothing where there is no radio at all: in QEMU it comes up, talks
# to itself about country codes and sits there -- 114 processes started against 119 without it, no crash, never
# restarted -- and it answers what the rest of the system keeps asking for anyway. com.apple.wifi.manager, which
# wifid registers itself rather than declaring in its plist, fell from 30 failed lookups a session to 3,
# com.apple.private.corewifi-xpc from 1 to none, and the session's whole failed-lookup count from 331 to 305.
# (Count a QEMU run log with its duplicate lines removed: run-darwin.sh prints launchd's log twice.)
# WIFID=0 leaves it out.
[ "${WIFID-1}" != 0 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.wifid"
# Native CommCenter: mkjobs.py preserves _LimitLoadToDeviceTree = baseband, so launchd starts
# CommCenter only when the loader emits /baseband (pcie2_mhi=2 / pcie2_cc=1). Inert otherwise.
[ "${COMMCENTER-1}" != 0 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.CommCenter"

# Location Services: the system's locationd was never in the job list, so its XPC registration
# was absent ("failed lookup: com.apple.locationd.registration" from wifid, SpringBoard and
# chronod) and Settings has no Location Services row at all. Naming it loads the daemon, its
# Mach services and the CoreLocation API; a source of positions is still missing (no GPS
# through the modem or the SSC, and network positioning goes through Apple's service), so this
# brings the entry and the API, not a fix. LOCATIOND=0 leaves it out.
[ "${LOCATIOND-1}" != 0 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.locationd"
# ... and routined, which locationd looks up while it initializes (com.apple.routined.registration);
# its program is in the image (usr/libexec/routined). fairplayd and searchpartyd are not in the
# rootfs extraction at all, so they stay out. ROUTINED=0 leaves it out.
[ "${ROUTINED-1}" != 0 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.routined"
# The installation stack, for TrollStore's own IPA path (its default "custom" method creates an
# app container through containermanagerd and registers with LSApplicationWorkspace; its
# "installd" method goes through MobileInstallation instead).  Off by default until a run shows
# the pair up without hurting the boot: INSTALLD=1 names installd and its proxy.
[ "${INSTALLD-0}" = 1 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.mobile.installd com.apple.mobile_installation_proxy"
# configd (SystemConfiguration) with its IPConfiguration plugin: the only DHCP client the port has
# that a QEMU virtio network can use ("net_test dhcp en0"); the phone's Wi-Fi gets its address
# without it.  CONFIGD=1 names it; off by default.
[ "${CONFIGD-0}" = 1 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.configd"
# The system resolver: "net_test resolve" answered "nodename nor servname" under QEMU once DHCP
# had given en0 an address, because nothing was listening for DNS.  DNS=1 names the responder and
# its helper; off by default (the phone's runs resolve hosts with the jobs they already carry).
[ "${DNS-0}" = 1 ] && DARWIN_JOBS="$DARWIN_JOBS com.apple.mDNSResponder com.apple.mDNSResponderHelper"
# The QCA6390's Bluetooth jobs. mkjobs.py's --rest deliberately denies these names, so a
# device with the radio names them here. com.apple.BlueTool becomes /redwood/bin/umi_bluetool
# in mkjobs.py when that program was put in this build's root: the kernel has already booted
# the controller, and stock BlueTool's Broadcom script contract would only take it down.
[ "${BLUETOOTH-0}" != 1 ] || DARWIN_JOBS="$DARWIN_JOBS com.apple.bluetoothd com.apple.BlueTool com.apple.BTServer.le com.apple.BTServer.avrcp com.apple.BTServer.map com.apple.BTServer.pbap com.apple.bluetoothuserd"
# The programs (file names) started with a library of ours inside them: "LIBRARY NAME..." per line
# (src/inject.c is libhakios.dylib, src/inject_sb.c is libhakios.sb.dylib, src/inject_media.c is
# libhakios.media.dylib).
# What Sileo runs from /bin (see the package manager's prefix below): the system image's /bin, or the
# boot volume's bin, bound over the Darwin volume's /bin when that is the root (src/init.c, flash_root).
SILEO_BIN="chmod cp mkdir mv rm"
# (libhakios.tweaks is the tweak loader of the package manager's prefix, src/inject_tweaks.c: in
# SpringBoard the library above opens it, here it is named for the programs that have no library of
# ours -- Settings, where a tweak's own pane belongs. Add a program's name to have tweaks in it.)
INJECT=${INJECT-"/redwood/lib/libhakios.dylib backboardd containermanagerd containermanagerd_system fileproviderd
/redwood/lib/libhakios.localstorage.dylib LocalStorageFileProvider
/redwood/lib/libhakios.sb.dylib SpringBoard
/redwood/lib/libhakios.media.dylib mediaserverd
/redwood/lib/libhakios.app.dylib Sileo VoiceMemos
/redwood/lib/libhakios.tweaks.dylib Preferences
/redwood/lib/libhakios.prefs.dylib Preferences
/redwood/lib/libhakios.hfr.dylib @apps
/redwood/lib/libhakios.vtfix.dylib @apps
/redwood/lib/libhakios.sydexc.dylib syncdefaultsd
/redwood/lib/libhakios.bluetooth.dylib bluetoothd
/redwood/lib/libhakios.commcenter.dylib CommCenter
/redwood/lib/libhakios.locationd.dylib locationd @apps"}
# WEATHERLOG=1: the Weather app started with a library that says every URL request it makes
# (src/inject_weatherlog.m; docs/weather-data-shim.md)
if [ -n "${WEATHERLOG:-}" ]; then
	# weatherd too: whether the forecast fetch happens in the app or in the
	# on-demand daemon (logs/151121-run.log: the app's own URLSession client
	# asks weather-edge for its config; the daemon was spawned later).
	INJECT="$INJECT
/redwood/lib/libhakios.weatherlog.dylib Weather WeatherWidget Preferences weatherd"
fi
# WEATHERJWT=1: weatherd's JWT service answers with a local token instead of
# asking FairPlay/Apple (src/inject_weatherjwt.m; the SEP wall leaves no real
# token on this hardware).
if [ -n "${WEATHERJWT:-}" ]; then
	INJECT="$INJECT
/redwood/lib/libhakios.weatherjwt.dylib weatherd"
fi
# STOREFRONT=1: on-device sapd Mescal signing + storefront/activation/fairplay shims for App Store catalog & Weather
if [ -n "${STOREFRONT:-}" ]; then
	store_lib=/redwood/lib/libhakios.store.dylib
	[ -n "${STORE_FROM_VAR:-}" ] && store_lib=/var/hakios/libhakios.store.dylib
	INJECT="$INJECT
$store_lib ${STORE_PROCS:-appstored amsaccountsd AppStore accountsd jetpackassetd}
/redwood/lib/libhakios.mescal.dylib accountsd amsaccountsd appstored itunesstored itunescloudd storekitd storekitagent gamed musicd videosubscriptionsd bookassetd bookdatastored promotedcontentd sportsd watchlistd askpermissiond mediasetupd appconduitd networkserviceproxy AppStore MobileStore Music Books News Podcasts Weather WeatherWidget com.apple.weatherkit.authservice
/redwood/lib/libhakios.fairplay.dylib fairplayd.H2
/redwood/lib/libhakios.mad.dylib mobileactivationd
/redwood/lib/libhakios.installd.dylib installd com.apple.MobileInstallationHelperService installcoordinationd"
	if [ -s "${ANI_DEPS:-$HOME/hakios-build/anisette-deps}/arm64/libapple_auth_adi_arm64.a" ] && \
	   [ -s "${ANI_DEPS:-$HOME/hakios-build/anisette-deps}/arm64/libmbedcrypto_arm64.a" ]; then
		INJECT="$INJECT
/redwood/lib/libhakios.anisette.dylib akd accountsd amsaccountsd AppStore appstored Preferences itunesstored cloudd ind familycircled findmydeviced remindd"
	else
		echo "build.sh: note: ANI_DEPS not found (${ANI_DEPS:-$HOME/hakios-build/anisette-deps}); skipping on-device redwood_anisetted / libhakios.anisette.dylib"
	fi
fi
mkdir -p obj

if [ -n "$PREBUILT" ]; then
	echo "build.sh: not compiling, using the programs in prebuilt/userland"
	for f in ../prebuilt/userland/*; do
		dst="obj/$(basename "$f")"
		# keep a file that did not change (and its time stamp): system.apfs depends on stage0
		cmp -s "$f" "$dst" || cp "$f" "$dst"
		# ensure executable bits survive Windows zip/unpack cycles (avoid launchd errno 13)
		chmod 0755 "$dst"
	done
	cp obj/hello hello
	chmod 0755 hello
else
	$CC $LD -o hello src/hello.c
	$CC -Ilibmini -c libmini/mini.c -o obj/mini.o
	$CC -c libmini/start.S -o obj/start.o
	for prog in init child stage0 var_store nfc_poll; do
		$CC -Ilibmini $LD -o obj/$prog.new src/$prog.c obj/mini.o obj/start.o
		# keep the old file (and its time stamp) when nothing changed: system.apfs depends on stage0
		cmp -s obj/$prog.new obj/$prog && rm obj/$prog.new || mv obj/$prog.new obj/$prog
	done
fi

if [ -n "$hdb_state" ]; then
	$DYN -o obj/hdb_ssh src/hdb_ssh.c
fi
if [ -f ../devices/thyme/tools/lockdown-usb.c ] && [ -f ../jb/root/var/jb/usr/lib/libssl.3.dylib ]; then
	SSL_INC=""
	if [ -d /usr/include/node/openssl/archs/darwin64-arm64-cc/no-asm/include/openssl ]; then
		SSL_INC="/usr/include/node/openssl/archs/darwin64-arm64-cc/no-asm/include"
		SSL_EXTRA="-I /usr/include/node"
	elif [ -d /usr/include/openssl ]; then
		rm -rf obj/openssl-inc
		mkdir -p obj/openssl-inc/openssl
		ln -sfn /usr/include/openssl/*.h obj/openssl-inc/openssl/
		for multi_ssl in /usr/include/*/openssl; do
			if [ -f "$multi_ssl/opensslconf.h" ]; then
				ln -sfn "$multi_ssl"/*.h obj/openssl-inc/openssl/
				break
			fi
		done
		SSL_INC="obj/openssl-inc"
		SSL_EXTRA=""
	fi
	if [ -n "$SSL_INC" ]; then
		echo "build.sh: building lockdown-usb"
		$DYN -O2 -fobjc-arc -I ../devices/thyme/tools \
			-c ../devices/thyme/tools/installation-inventory.m \
			-o obj/installation-inventory.o
		$DYN -O2 -I ../kernel/drivers/core -I src -I "$SSL_INC" $SSL_EXTRA \
			-framework CoreFoundation -framework Security -framework Foundation \
			-framework MobileCoreServices -framework CoreGraphics -framework ImageIO \
			-lobjc -lresolv -lz \
			../jb/root/var/jb/usr/lib/libssl.3.dylib ../jb/root/var/jb/usr/lib/libcrypto.3.dylib \
			-Wl,-rpath,/var/jb/usr/lib \
			-o obj/lockdown-usb \
			../devices/thyme/tools/lockdown-usb.c \
			../devices/thyme/tools/lockdown-pairing.c \
			../devices/thyme/tools/lockdown-tls.c \
			../devices/thyme/tools/afc-ram.c \
			../devices/thyme/tools/screenshot-link.c \
			../devices/thyme/tools/syslog-kmsg.c \
			obj/installation-inventory.o
	fi
fi

# --- the small image ------------------------------------------------------------------------------
rm -rf root
mkdir -p root/sbin root/bin root/etc root/share root/LaunchDaemons
cp obj/init root/sbin/init
cp obj/child root/bin/child
if [ -n "$hdb_state" ]; then
	install -m 0755 obj/hdb_ssh root/bin/
	install -d -m 0700 root/etc/hdb
	install -m 0600 "$hdb_state/peer" "$hdb_state/authorized_keys" "$hdb_state/host_key" root/etc/hdb/
	install -m 0600 hdb_sshd_config root/etc/hdb/sshd_config
fi
if [ -f obj/lockdown-usb ]; then
	install -m 0755 obj/lockdown-usb root/bin/
fi
# The data volume into the flash and back (src/var_store.c), and the job that saves it when a run
# ends: the program and its job together, away from the Darwin job list below, which several working
# copies are editing at once.
[ -f obj/var_store ] && cp obj/var_store root/bin/
[ -f obj/nfc_poll ] && cp obj/nfc_poll root/bin/
cp com.hakios.varstore.plist root/LaunchDaemons/
echo "Darwin on hakios: image built $(date '+%Y-%m-%d %H:%M')" > root/etc/motd
# 300000 bytes, byte i = (i*31 + (i>>8)) & 0xff; init verifies it through read() and mmap()
python3 -c "import sys; sys.stdout.buffer.write(bytes((i*31 + (i>>8)) & 0xff for i in range(300000)))" > root/share/pattern.bin
# EXTRA_SHARE: whole directories of data for a one-off diagnostic, each under its own name. Here and
# not in root/bin, because what goes in is not a program: a generated test suite is modules and the
# bytes they read, and the job list runs it by its own run.sh. -L so that a directory assembled out
# of symbolic links arrives as files, since the image is made from this tree and not from the links'
# targets.
for d in $EXTRA_SHARE; do
	[ -d "$d" ] || { echo "build.sh: EXTRA_SHARE: $d is not a directory"; exit 1; }
	cp -rL "$d" root/share/
done
# Metal's compiled shader stages from an earlier boot (tools/metal-cache-seed.sh puts them in
# userland/hakios-metal-cache): the window server reads them from /redwood/share/hakios-metal-cache
# (HakiosMetalCA.m: HM_CACHE_SEED) instead of compiling CoreAnimation's shaders during the first minute
# of the boot. Stages compiled by another build of the compiler are filed under other names and simply
# not found, so a stale seed costs room and nothing else.
rm -rf root/share/hakios-metal-cache
if [ -d hakios-metal-cache ] && [ -n "$(ls hakios-metal-cache 2>/dev/null)" ]; then
	cp -r hakios-metal-cache root/share/
	echo "build.sh: $(ls hakios-metal-cache | wc -l | tr -d ' ') compiled Metal stages seeded into /redwood/share/hakios-metal-cache"
fi
if [ -d $DARWIN/rootfs/usr/lib ]; then
	if [ -z "$PREBUILT" ]; then
		# ordinary dynamically linked programs of our own, built against the Darwin SDK
		$DYN -o obj/hello_dyn src/hello_dyn.c
		$DYN -framework CoreFoundation -o obj/svc_test src/svc_test.c
		$DYN -Wno-four-char-constants -framework CoreFoundation -framework IOSurface -o obj/surf_test src/surf_test.c
		$DYN -o obj/rwtouch src/rwtouch.c
		$DYN -framework CoreFoundation -framework AudioToolbox -framework CoreAudio -framework AVFoundation -lobjc -o obj/sound_test src/sound_test.c
		$DYN -framework CoreFoundation -lMobileGestalt -o obj/mg_test src/mg_test.c
		$DYN -framework CoreFoundation -framework AVFoundation -lobjc -o obj/torch_test src/torch_test.c
		$DYN -O2 -o obj/camera_test src/camera_test.c src/camera_isp.c
		$DYN -fobjc-arc -framework Foundation -framework AVFoundation -o obj/camera_avtest src/camera_avtest.m
		# (the microphone as an application records: allowed to, by an entitlement, if ldid is there)
		$DYN -framework CoreFoundation -framework AVFoundation -lobjc -o obj/record_test src/record_test.c &&
			{ ${LDID:-ldid} -Ssrc/record_test.entitlements obj/record_test 2>/dev/null ||
			  echo "build.sh: no ldid: record_test is unsigned, and the system may not let it record"; }
		$DYN -o obj/cpu_test src/cpu_test.c
		# which processes take the processors, every few seconds (src/cputop.c; rc.jobs.cputop)
		$DYN -o obj/cputop src/cputop.c
		$DYN -framework CoreFoundation -framework IOSurface -o obj/cow_test src/cow_test.c
		$DYN -framework CoreFoundation -framework CoreGraphics -framework IOSurface -o obj/cg_test src/cg_test.c
		# what Darwin here believes about Metal, and what CoreImage does without it (src/metal_test.m);
		# OpenGLES for the CIContext made over an EAGLContext, which is deprecated and the point
		$DYN -fobjc-arc -Wno-deprecated-declarations -framework Foundation -framework CoreGraphics \
			-framework CoreImage -framework IOKit -framework Metal -framework OpenGLES \
			-lMobileGestalt -o obj/metal_test src/metal_test.m
		# what Metal makes of VectorKit's pipeline library: nil, a library with nil pipelines, or built ones
		# (src/pipelinelib_test.m; RC_JOBS=rc.jobs.pipetest)
		$DYN -framework Foundation -framework Metal -o obj/pipelinelib_test src/pipelinelib_test.m
		# what CoreAnimation and UIKit believe the screen's frame rate is (src/fps_info.m)
		$DYN -fobjc-arc -framework Foundation -framework QuartzCore -o obj/fps_info src/fps_info.m
		$DYN -o obj/shm_test src/shm_test.c
		$DYN -o obj/apfs_mmap_test src/apfs_mmap_test.c
		$DYN -o obj/vol_ls src/vol_ls.c
		$DYN -framework CoreFoundation -framework CoreGraphics -framework ImageIO -o obj/snap_test src/snap_test.c
		# a process by name, for the scenes that have to terminate one (no killall in the image)
		$DYN -lproc -o obj/killby src/killby.c
		$DYN -framework CoreFoundation -framework CoreGraphics -framework CoreText -o obj/font_test src/font_test.c
		$DYN -fobjc-arc -framework Foundation -framework SystemConfiguration -o obj/net_test src/net_test.m
		if [ -f obj/amr-arm64/lib/libopencore-amrnb.a ]; then
			$DYN -Os -Wl,-dead_strip -Wl,-x -Iobj/amr-arm64/include -o obj/volte_rtp src/volte_rtp.c \
				obj/amr-arm64/lib/libopencore-amrnb.a obj/amr-arm64/lib/libopencore-amrwb.a \
				obj/amr-arm64/lib/libvo-amrwbenc.a -lc++ -lpthread
		fi
		$DYN -fobjc-arc -Wno-four-char-constants -framework Foundation -framework AudioToolbox -framework CoreAudio -lobjc -o obj/volte_probe src/volte_probe.m &&
			{ ${LDID:-ldid} -Ssrc/volte_probe.entitlements obj/volte_probe 2>/dev/null || true; }
		# what CoreLocation says about location services (src/loc_test.m)
		$DYN -fobjc-arc -framework Foundation -framework CoreLocation -framework CoreFoundation -o obj/loc_test src/loc_test.m
		# SDX55M QMI LOC GNSS -> CoreLocation bridge daemon (src/umi_gnssd.m)
		$DYN -Os -Wl,-dead_strip -Wl,-x -fobjc-arc -framework Foundation -framework CoreLocation -lobjc -o obj/umi_gnssd src/umi_gnssd.m &&
			{ ${LDID:-ldid} -Ssrc/umi_gnssd.entitlements obj/umi_gnssd 2>/dev/null || true; }
		# WeatherDaemon's switches for the mobile user (src/weatherprefs.c)
		$DYN -framework CoreFoundation -o obj/weatherprefs src/weatherprefs.c
		# Thermal pressure bridge: kern.hakios.thermal_pressure -> com.apple.system.thermalpressurelevel
		$DYN -framework CoreFoundation -framework IOKit -o obj/thermald src/thermald.c
		# fairplayd's two Mach service names, answered by a logger (src/fairplaystub.c; FAIRPLAYSTUB=1 scene)
		if [ -n "${FAIRPLAYSTUB:-}" ]; then
			# (the SDK has no libxpc to link: the calls resolve from the system's own at run time)
			$DYN -fblocks -framework Foundation -Wl,-undefined,dynamic_lookup -o obj/fairplaystub src/fairplaystub.c
		fi
		# a plist as XML on the console, for the binary stores a run must report (src/plistcat.m)
		$DYN -fobjc-arc -framework Foundation -framework CoreFoundation -o obj/plistcat src/plistcat.m
		# whether the privacy settings classes Settings names resolve here (src/clcheck.m)
		$DYN -fobjc-arc -framework Foundation -o obj/clcheck src/clcheck.m
		# SystemConfiguration's view of the network next to the sockets' (src/reach_test.m)
		$DYN -fobjc-arc -framework Foundation -framework SystemConfiguration -o obj/reach_test src/reach_test.m
		# the personas launchd keeps looking for, if the kernel lets an entitled program make them (src/persona_test.c)
		$DYN -o obj/persona_test src/persona_test.c &&
			{ ${LDID:-ldid} -Ssrc/persona_test.entitlements obj/persona_test 2>/dev/null ||
			  echo "build.sh: no ldid: persona_test is unsigned, and the persona syscalls will be refused"; }
		# load persisted /private/var/keybags/systembag.kb into AppleKeyStore before launchd starts
		$DYN -framework CoreFoundation -framework IOKit -o obj/keybag_load src/keybag_load.c
		# the setup-completion preferences a new phone has and this port never wrote (src/setup_seed.c)
		$DYN -framework CoreFoundation -o obj/setup_seed src/setup_seed.c
		# whether MobileContainerManager can make an app container at all, which is what
		# TrollStore's IPA install stands on (src/mcm_test.m; rc.jobs.mcmtest)
		$DYN -fobjc-arc -framework Foundation -framework CoreFoundation -o obj/mcm_test src/mcm_test.m &&
			{ ${LDID:-ldid} -Ssrc/mcm_test.entitlements obj/mcm_test 2>/dev/null ||
			  echo "build.sh: no ldid: mcm_test is unsigned, and MobileContainerManager will answer 98"; }
		# one URL into one file: the payload cannot carry an IPA beside the kernel (src/hk_download.m)
		$DYN -fobjc-arc -framework Foundation -o obj/hk_download src/hk_download.m
		# drop to a user and exec a binary with its stderr kept (src/runas.c; rc.jobs.almapsrunas)
		$DYN -o obj/runas src/runas.c
		# stand in for an app's executable and keep its stderr (src/execwrap.c; rc.jobs.almapswrap)
		$DYN -o obj/execwrap src/execwrap.c
		# whether a process that dropped to 501 becomes root through a spawn persona, which is
		# exactly how TrollApps runs TrollStore's helper (src/persona_spawn_test.m)
		$DYN -fobjc-arc -framework Foundation -o obj/persona_spawn_test src/persona_spawn_test.m &&
			{ ${LDID:-ldid} -Ssrc/persona_spawn_test.entitlements obj/persona_spawn_test 2>/dev/null ||
			  echo "build.sh: no ldid: persona_spawn_test is unsigned, and the persona spawn may be refused"; }
		# the smallest application that can ask for a position: a bundle identifier and a
		# usage description, which a command line program has not (src/LocProbe.m)
		mkdir -p obj/LocProbe.app &&
			$DYN -fobjc-arc -framework Foundation -framework UIKit -framework CoreLocation \
				-o obj/LocProbe.app/LocProbe src/LocProbe.m &&
			cp LocProbe-Info.plist obj/LocProbe.app/Info.plist &&
			{ ${LDID:-ldid} -Ssrc/locprobe.entitlements obj/LocProbe.app/LocProbe 2>/dev/null || true; }
		# (No self-built weather or map apps: the owner wants existing apps, installed as
		# IPAs, not replacements written here.  HakiosWeather/HakiosMaps were removed on
		# 2026-11-18 after they had served their probes.)
		# a scene that must not be suspended by the system idle sleep (src/sleep_hold.c)
		# one URL over NSURLSession, for the TLS-stall question (src/https_test.m)
		$DYN -fobjc-arc -framework Foundation -o obj/https_test src/https_test.m
		$DYN -framework IOKit -o obj/sleep_hold src/sleep_hold.c
		# a scheduled wake plus a real sleep, for the wake-from-sleep Wi-Fi path (src/pm_wake.c)
		$DYN -framework IOKit -framework CoreFoundation -o obj/pm_wake src/pm_wake.c
		# (with an entitlement for "battery_test open URL", if ldid is there: src/battery_test.c)
		$DYN -framework CoreFoundation -framework IOKit -lsqlite3 -o obj/battery_test src/battery_test.c &&
			{ ${LDID:-ldid} -Ssrc/battery_test.entitlements obj/battery_test 2>/dev/null ||
			  echo "build.sh: no ldid: battery_test is unsigned, and SpringBoard will not open URLs for it"; }
		# (the keychain answers only a program that has a keychain access group: signed with one, if ldid is there)
		$DYN -framework CoreFoundation -framework Security -o obj/keychain_test src/keychain_test.c &&
			{ ${LDID:-ldid} -Ssrc/keychain_test.entitlements obj/keychain_test 2>/dev/null ||
			  echo "build.sh: no ldid: keychain_test is unsigned, and the keychain will refuse it (-34018)"; }
		# (and wifid's way of keeping a network's password, by wifid's name: src/wifipw_test.c)
		$DYN -framework CoreFoundation -framework Security -o obj/wifipw_test src/wifipw_test.c &&
			{ ${LDID:-ldid} -Ssrc/wifipw_test.entitlements obj/wifipw_test 2>/dev/null ||
			  echo "build.sh: no ldid: wifipw_test is unsigned, and the keychain will refuse it (-34018)"; }
		# the network's password where Auto-Join looks, from fw/network at boot (src/wifipw_seed.c)
		$DYN -framework CoreFoundation -framework Security -o obj/wifipw_seed src/wifipw_seed.c &&
			{ ${LDID:-ldid} -Ssrc/wifipw_test.entitlements obj/wifipw_seed 2>/dev/null ||
			  echo "build.sh: no ldid: wifipw_seed is unsigned, and the keychain will refuse it"; }
		# our library for inside stock Darwin programs (the jobs in INJECT are started with it)
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.dylib -framework CoreFoundation -framework IOKit -lobjc \
			-o obj/libhakios.dylib src/inject.c
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.sb.dylib -framework CoreFoundation -framework CoreGraphics -framework IOKit -framework IOSurface -framework ImageIO -lobjc \
			-o obj/libhakios.sb.dylib src/inject_sb.c
		# ... the tweak loader of the package manager's prefix (src/inject_tweaks.c): it goes into a
		# program either as the one library the kernel inserts or opened by a library of ours
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.tweaks.dylib -framework CoreFoundation -lobjc \
			-o obj/libhakios.tweaks.dylib src/inject_tweaks.c
		# ... and the Location Services row in Settings (src/inject_prefs.c): the row this
		# port's Preferences filters out of Privacy.plist, inserted at page load
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.prefs.dylib -framework CoreFoundation -lobjc \
			-o obj/libhakios.prefs.dylib src/inject_prefs.c
		$DYN -Os -Wl,-dead_strip -Wl,-x -dynamiclib -install_name /redwood/lib/libhakios.hfr.dylib -framework CoreFoundation -lobjc \
			-o obj/libhakios.hfr.dylib src/inject_hfr.c
		$DYN -Os -Wl,-dead_strip -Wl,-x -dynamiclib -install_name /redwood/lib/libhakios.vtfix.dylib -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox \
			-o obj/libhakios.vtfix.dylib src/inject_vtfix.c
		# an uncaught exception's stack on the console, for a daemon that dies before it logs (src/inject_exc.c)
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.sydexc.dylib -framework Foundation -lobjc \
			-o obj/libhakios.sydexc.dylib src/inject_exc.m
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.localstorage.dylib -framework FileProvider \
			-o obj/libhakios.localstorage.dylib src/inject_localstorage.c
		# the Weather app's URL requests and libxpc traffic, for the data-shim
		# question (src/inject_weatherlog.m; the interpose table needs the xpc
		# symbols looked up at load, hence dynamic_lookup)
		if [ -n "${WEATHERLOG:-}" ]; then
			$DYN -fblocks -dynamiclib -install_name /redwood/lib/libhakios.weatherlog.dylib -framework Foundation -lobjc \
				-Wl,-undefined,dynamic_lookup \
				-o obj/libhakios.weatherlog.dylib src/inject_weatherlog.m
		fi
		# weatherd's JWT service answered locally (src/inject_weatherjwt.m)
		if [ -n "${WEATHERJWT:-}" ]; then
			$DYN -fblocks -dynamiclib -install_name /redwood/lib/libhakios.weatherjwt.dylib -framework Foundation -lobjc \
				-o obj/libhakios.weatherjwt.dylib src/inject_weatherjwt.m
		fi
		# App Store catalog / AMS Mescal signing / mobileactivation / fairplay fast-fail shims (STOREFRONT=1)
		if [ -n "${STOREFRONT:-}" ]; then
			$DYN -dynamiclib -install_name /redwood/lib/libhakios.mescal.dylib -framework Foundation -lobjc -fobjc-arc \
				-o obj/libhakios.mescal.dylib src/inject_mescal.m
			$DYN -fblocks -dynamiclib -install_name /redwood/lib/libhakios.store.dylib -framework CoreFoundation -lobjc -lc++abi -framework Foundation \
				-o obj/libhakios.store.dylib src/inject_store.c
			$DYN -fblocks -dynamiclib -install_name /redwood/lib/libhakios.fairplay.dylib -framework CoreFoundation -framework IOKit -lobjc -Wl,-undefined,dynamic_lookup \
				-o obj/libhakios.fairplay.dylib src/inject_fairplay.c
			$DYN -fblocks -dynamiclib -install_name /redwood/lib/libhakios.mad.dylib -framework CoreFoundation -lobjc -Wl,-undefined,dynamic_lookup \
				-o obj/libhakios.mad.dylib src/inject_mad.c
			$DYN -Wall -Wextra -o obj/redwood_fpdec src/redwood_fpdec.c
			if [ -n "${LDID:-}" ]; then "$LDID" -S obj/redwood_fpdec; fi
			$DYN -dynamiclib -install_name /redwood/lib/libhakios.installd.dylib -framework CoreFoundation -lobjc -Wall -Wextra \
				-o obj/libhakios.installd.dylib src/inject_installd.c
			ANI_DEPS=${ANI_DEPS:-$HOME/hakios-build/anisette-deps}
			if [ -s "$ANI_DEPS/arm64/libapple_auth_adi_arm64.a" ] && [ -s "$ANI_DEPS/arm64/libmbedcrypto_arm64.a" ]; then
				${DYN/xnu-clang/xnu-clang++} -miphoneos-version-min=16.5 -std=c++20 -fobjc-arc -Wall -Wextra \
					-I"$ANI_DEPS/apple-auth/include" -I"$ANI_DEPS/arm64/aa_inc" -I"$ANI_DEPS/mbedtls/include" \
					src/redwood_anisetted.mm src/redwood_fp_enroll.cpp \
					"$ANI_DEPS/arm64/libapple_auth_adi_arm64.a" \
					"$ANI_DEPS/arm64/libmbedcrypto_arm64.a" \
					-framework Foundation -framework Security \
					-o obj/redwood_anisetted
				if [ -n "${LDID:-}" ]; then "$LDID" -S obj/redwood_anisetted; fi
				$DYN -dynamiclib -install_name /redwood/lib/libhakios.anisette.dylib -framework Foundation -framework Security -lobjc -fobjc-arc -Wall -Wextra \
					-o obj/libhakios.anisette.dylib src/inject_anisette.m
			fi
			NAC_DEPS=${NAC_DEPS:-$HOME/hakios-build/nacd-deps}
			if [ -s "$NAC_DEPS/lib/libunicorn_arm64.a" ] && [ -s "$NAC_DEPS/lib/libipa_nac_ios.a" ]; then
				${DYN/xnu-clang/xnu-clang++} -miphoneos-version-min=16.5 -std=c++20 -O2 -fobjc-arc \
					-I"$NAC_DEPS/iOSStore/app/src/main/cpp" -isystem "$NAC_DEPS/include" -Isrc \
					src/redwood_nacd.mm \
					"$NAC_DEPS/lib/libipa_nac_ios.a" "$NAC_DEPS/lib/libunicorn_arm64.a" \
					-framework Foundation -framework Security -lz -lcompression -lpthread \
					-o obj/redwood_nacd
				if [ -n "${LDID:-}" ]; then "$LDID" -S obj/redwood_nacd; fi
			fi
		fi
		# ... and inside an application, to say what killed it (src/inject_app.c)
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.app.dylib -framework CoreFoundation -lobjc \
			-o obj/libhakios.app.dylib src/inject_app.c
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.bluetooth.dylib \
			-framework CoreFoundation -framework IOKit -lobjc \
			-o obj/libhakios.bluetooth.dylib src/inject_bluetooth.c
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.commcenter.dylib \
			-framework CoreFoundation -lMobileGestalt \
			-o obj/libhakios.commcenter.dylib src/inject_commcenter.c
		$DYN -dynamiclib -install_name /redwood/lib/libhakios.locationd.dylib \
			-framework CoreFoundation -lMobileGestalt -lobjc \
			-o obj/libhakios.locationd.dylib src/inject_locationd.c
		# The QCA bootstrap responder, and the computer name Bluetooth Settings reads through
		# SCDynamicStoreCopyComputerName (src/umi_bluetool.c, src/scname.c).
		if [ "${BLUETOOTH-0}" = 1 ]; then
			$DYN -fblocks -framework CoreFoundation -framework IOKit -o obj/umi_bluetool src/umi_bluetool.c
		fi
		$DYN -framework CoreFoundation -framework SystemConfiguration -o obj/scname src/scname.c
		$DYN -O2 -dynamiclib -install_name /redwood/lib/libhakios.media.dylib -framework CoreFoundation -framework CoreMedia \
			-framework CoreVideo -framework IOSurface -lobjc \
			-o obj/libhakios.media.dylib src/inject_media.c src/camera_device.c src/camera_isp.c
		# the output device of the audio server: a plug-in for CoreAudio's HAL
		$DYN -bundle -framework CoreFoundation -o obj/HakiosAudio src/audio_plugin.c
		# the plug-in Metal loads when the kernel names it (boot-arg metal=1): a device, its buffers and the libraries it reads
		# (src/HakiosMetal.m, src/hakios_metallib.c; tools/metal-plugin-test.sh tries the same objects on a Mac)
		# With hakios-metal (hakios-metal/ in this tree, `make ios` in it; or one beside this tree, or at HAKIOS_METAL=): buffers in
		# the GPU's memory, command buffers, and blits done by the GPU when the kernel has one (gpu=1). Without it, the plug-in as before.
		# (out/ios/ since hakios-metal took vcvkk's history; out/darwin/ is where the older trees built it)
		HM=${HAKIOS_METAL:-}
		if [ -z "$HM" ]; then
			HM=./metal
			[ -f $HM/out/ios/libhakios-metal.a ] || [ ! -f ../../hakios-metal/out/ios/libhakios-metal.a ] || HM=../../hakios-metal
		fi
		METAL_GPU=
		for HM_OUT in $HM/out/ios $HM/out/darwin; do
			if [ -f $HM_OUT/libhakios-metal.a ]; then
				METAL_GPU="-DHAKIOS_METAL_GPU -I$HM/include $HM_OUT/libhakios-metal.a -lc++ -framework IOKit -framework IOSurface"
				# built with its compiler (make ios MESA=1): Mesa's archives of our iOS build too, as hakios-metal's
				# tools/compiler.mk lists them (HAKIOS_METAL_IOS_MESA_LIBS)
				NM_MACHO=$(command -v llvm-nm || command -v "$THEOS/toolchain/linux/iphone/bin/nm" || command -v nm)
				if "$NM_MACHO" -g "$HM_OUT/libhakios-metal.a" 2>/dev/null | grep -q " U _air_"; then
					MB=../kernel/xnu-deps/build/mesa/build-softpipe-freedreno
					for a in src/compiler/air/libair.a src/freedreno/ir3/libfreedreno_ir3.a src/freedreno/isa/libir3encode.a \
					    src/freedreno/isa/libir3decode.a src/compiler/isaspec/libisaspec.a src/compiler/nir/libnir.a \
					    src/compiler/libcompiler.a src/freedreno/fdl/libfreedreno_layout.a \
					    src/freedreno/common/libfreedreno_common.a src/util/libmesa_util.a src/util/libmesa_util_sse41.a \
					    src/util/blake3/libblake3.a src/c11/impl/libmesa_util_c11.a; do
						METAL_GPU="$METAL_GPU $MB/$a"
					done
					METAL_GPU="$METAL_GPU -lz -lm"
					echo "build.sh: ... with its compiler (Mesa's archives from $MB)"
				fi
				echo "build.sh: HakiosMetal with hakios-metal ($HM_OUT)"
				break
			fi
		done
		# the plug-in itself is hakios-metal's now (plugin/, where it is tested); the copy in src/ is for a tree without it
		METAL_SRC=src
		if [ -f $HM/plugin/HakiosMetal.m ]; then
			METAL_SRC=$HM/plugin
			echo "build.sh: HakiosMetal from $HM/plugin"
		fi
		if [ "${METAL_PLUGIN:-}" = ca ]; then
			# METAL_PLUGIN=ca: the plug-in that serves CoreAnimation's window server (src/HakiosMetalCA.m, vcvkk's with
			# this tree's shader choice), over hakios-metal built with its compiler (make ios MESA=1); the window server
			# also wants QuartzCore's default.metallib (tools/ca-metallib.py, EXTRA_SHARE=, boot-arg ca_metallib=)
			echo "build.sh: HakiosMetal for CoreAnimation (src/HakiosMetalCA.m)"
			# M2V=1: with UniXNU's Metal on Vulkan inside, the device boot-arg metal_m2v=1 gives the window server
			M2V_OBJS=
			if [ -n "${M2V:-}" ] && [ -f ../kernel/xnu-deps/build/m2v/out/frontend.o ]; then
				M2V_OBJS="../kernel/xnu-deps/build/m2v/out/frontend.o ../kernel/xnu-deps/build/m2v/out/libadreno_metal_bridge.a -framework CoreFoundation -lc++ -Wl,-dead_strip"
				echo "build.sh: with UniXNU's Metal on Vulkan (metal_m2v=1)"
			fi
			$DYN -bundle -framework Foundation -framework IOKit -framework IOSurface -framework Metal -lobjc \
				-I$HM/include -o obj/HakiosMetal src/HakiosMetalCA.m $METAL_GPU $M2V_OBJS \
				-Wl,-U,_native_bridge_metal_variant_hook -Wl,-U,_native_bridge_metal_open \
				-Wl,-U,_native_bridge_metal_first_problem -Wl,-U,_native_bridge_metal_status -Wl,-U,_native_bridge_metal_formats
		else
		$DYN -bundle -framework Foundation -framework Metal -lobjc -I$METAL_SRC -o obj/HakiosMetal $METAL_SRC/HakiosMetal.m \
			$METAL_SRC/hakios_metallib.c $METAL_GPU
		fi
		if [ -n "$GL" ]; then
			# the OpenGL ES library, and the table of functions that hands CoreAnimation's calls to it
			# (Mesa says beside the library what it was built from: one from other patches is built again)
			M=../kernel/xnu-deps/build/mesa/out
			[ "$(cat $M/built-from 2>/dev/null)" = "$(cat ../tools/mesa/*.patch ../tools/mesa/hakios-drm/* | sha256sum)" ] ||
				../tools/mk-mesa.sh
			./mkeagl.py src/eagl_slots.txt $M/gl.xml $M/exported-gl.txt src/eagl.c > obj/eagl_gen.h
			$DYN -dynamiclib -install_name /redwood/lib/libhakios.gl.dylib -Iobj -framework CoreFoundation \
				-framework IOKit -framework IOSurface -lobjc $M/libOSMesa.8.dylib -o obj/libhakios.gl.dylib \
				src/eagl.c src/gl_osmesa.c
			$DYN -framework CoreFoundation -framework IOKit $M/libOSMesa.8.dylib -o obj/gl_test src/gl_test.c
			# ... and what this GPU makes of an unsigned integer turned into a float (src/u2f_test.c)
			$DYN $M/libOSMesa.8.dylib -o obj/u2f_test src/u2f_test.c
			cp $M/libOSMesa.8.dylib obj/
			# air_run draws with a Metal shader translated by the AIR frontend
			# and reads the pixels back (docs/air.md). It is built inside the
			# Mesa build, because it needs Gallium itself and not the gl*
			# entry points this library exports; AIR=1 tools/mk-mesa.sh makes
			# it, and it is copied in when it is there.
			[ -f $M/air_run ] && cp $M/air_run obj/air_run
		fi
		if [ -n "${TURNIP:-}" ]; then
			# Turnip and its smallest whole round (src/vk_test.c): built by tools/mk-turnip.sh into the Mesa tree's out/
			M=../kernel/xnu-deps/build/mesa/out
			[ -f $M/libvulkan_freedreno.dylib ] || ../tools/mk-turnip.sh
			$DYN -I../kernel/xnu-deps/build/mesa/mesa-25.0.7/include -o obj/vk_test src/vk_test.c
			cp $M/libvulkan_freedreno.dylib obj/
			if [ -n "${M2V:-}" ]; then
				V=../kernel/xnu-deps/build/m2v/out
				[ -f $V/frontend.o ] || ../tools/mk-m2v.sh
				${DYN/xnu-clang/xnu-clang++} -fobjc-arc -o obj/m2v_test src/m2v_test.m $V/frontend.o $V/libadreno_metal_bridge.a \
					-framework Foundation -framework Metal -framework IOSurface -framework CoreFoundation -lc++ -lobjc
			fi
		fi
	fi
	cp obj/hello_dyn obj/svc_test obj/surf_test obj/rwtouch obj/mg_test root/bin/
	[ -f obj/cpu_test ] && cp obj/cpu_test root/bin/        # (a prebuilt/ from before this program has none)
	[ -f obj/cputop ] && cp obj/cputop root/bin/
	[ -f obj/cow_test ] && cp obj/cow_test root/bin/
	[ -f obj/cg_test ] && cp obj/cg_test root/bin/
	[ -f obj/shm_test ] && cp obj/shm_test root/bin/
	[ -f obj/apfs_mmap_test ] && cp obj/apfs_mmap_test root/bin/
	[ -f obj/vol_ls ] && cp obj/vol_ls root/bin/
	[ -f obj/snap_test ] && cp obj/snap_test root/bin/
	[ -f obj/killby ] && cp obj/killby root/bin/
	[ -f obj/font_test ] && cp obj/font_test root/bin/
	[ -f obj/metal_test ] && cp obj/metal_test root/bin/
	[ -f obj/pipelinelib_test ] && cp obj/pipelinelib_test root/bin/
	[ -f obj/fps_info ] && cp obj/fps_info root/bin/
	[ -f obj/net_test ] && cp obj/net_test root/bin/
	[ -f obj/volte_probe ] && cp obj/volte_probe root/bin/
	[ -f obj/volte_rtp ] && cp obj/volte_rtp root/bin/
	[ -f obj/loc_test ] && cp obj/loc_test root/bin/
	[ -f obj/umi_gnssd ] && cp obj/umi_gnssd root/bin/
	[ -f obj/weatherprefs ] && cp obj/weatherprefs root/bin/
	[ -f obj/thermald ] && cp obj/thermald root/bin/
	[ -f obj/plistcat ] && cp obj/plistcat root/bin/
	[ -f obj/clcheck ] && cp obj/clcheck root/bin/
	[ -f obj/reach_test ] && cp obj/reach_test root/bin/
	[ -f obj/persona_test ] && cp obj/persona_test root/bin/
	[ -f obj/keybag_load ] && cp obj/keybag_load root/bin/
	[ -f obj/setup_seed ] && cp obj/setup_seed root/bin/
	[ -f obj/mcm_test ] && cp obj/mcm_test root/bin/
	[ -f obj/hk_download ] && cp obj/hk_download root/bin/
	[ -f obj/runas ] && cp obj/runas root/bin/
	[ -f obj/execwrap ] && cp obj/execwrap root/bin/
	[ -f obj/persona_spawn_test ] && cp obj/persona_spawn_test root/bin/
	# the probe application travels in the root image; a scene copies it into /var/jb/Applications,
	# runs uicache, and opens it (the system volume itself is read only)
	if [ -d obj/LocProbe.app ]; then
		mkdir -p root/fw/locprobe
		cp -R obj/LocProbe.app root/fw/locprobe/
		# and as an IPA, for TrollStore's own install path (rc.jobs.tstore): a scene opens the
		# file URL into TrollStore, which installs it the way it installs any IPA (tools/ipa.py
		# keeps the bundle's modes, which zip(1) on this host is not here to do)
		python3 ../tools/ipa.py obj/LocProbe.app obj/LocProbe.ipa
		mkdir -p root/fw/ipa
		cp obj/LocProbe.ipa root/fw/ipa/
	fi
	# TrollStore's and TrollApps' preferences: install without asking, and a known source list,
	# so a scene can drive them (see the files)
	mkdir -p root/share/trollstore
	cp trollstore/*.plist root/share/trollstore/
	# Curated mainland-China-accessible Rootless Sileo repositories
	if [ -f share/sileo/sileo.sources ]; then
		mkdir -p root/share/sileo
		cp share/sileo/sileo.sources root/share/sileo/sileo.sources
	fi
	# ldid, which the helper spawns from TrollStore's own container bundle: mcm_test puts this
	# copy there, and without it the helper returns 173 before it ever applies CoreTrust.  It
	# used to arrive as an EXTRA_SHARE from /tmp, so the first clean `rm -rf root` rebuild
	# silently dropped it and the store stopped installing (the 16:03 run, 2026-11-18).
	mkdir -p root/share/tsldid
	if [ "${SLIM_VAR_LIBS:-}" = 1 ]; then
		ln -sf /private/var/hakios/lib/ldid root/share/tsldid/ldid
	else
		cp trollstore/tsldid/ldid root/share/tsldid/ldid
		chmod 755 root/share/tsldid/ldid
	fi
	# (the self-built weather and map screens were removed on 2026-11-18: the owner
	# wants existing apps, installed as IPAs, not replacements written here)
	[ -f obj/https_test ] && cp obj/https_test root/bin/
	[ -f obj/sleep_hold ] && cp obj/sleep_hold root/bin/
	[ -f obj/pm_wake ] && cp obj/pm_wake root/bin/
	[ -f obj/battery_test ] && cp obj/battery_test root/bin/
	[ -f obj/keychain_test ] && cp obj/keychain_test root/bin/
	[ -f obj/wifipw_test ] && cp obj/wifipw_test root/bin/
	[ -f obj/wifipw_seed ] && cp obj/wifipw_seed root/bin/
	[ -f obj/sound_test ] && cp obj/sound_test root/bin/
	[ -f obj/torch_test ] && cp obj/torch_test root/bin/
	[ -f obj/camera_test ] && cp obj/camera_test root/bin/
	[ -f obj/camera_avtest ] && cp obj/camera_avtest root/bin/
	[ -f obj/record_test ] && cp obj/record_test root/bin/
	if [ "${BLUETOOTH-0}" = 1 ]; then
		if [ ! -f obj/umi_bluetool ] && [ -f ../bin/umi_bluetool ]; then cp ../bin/umi_bluetool obj/; fi
		if [ -f obj/umi_bluetool ]; then cp obj/umi_bluetool root/bin/; fi
	fi
	if [ ! -f obj/scname ] && [ -f ../bin/scname ]; then cp ../bin/scname obj/; fi
	if [ -f obj/scname ]; then cp obj/scname root/bin/; fi
	for f in $EXTRA; do cp "$f" root/bin/; done
	# /dev and /private/var exist so that this image can also be the root on its own:
	# devfs is mounted on /dev, and init puts a ramfs on /private/var
	mkdir -p root/dev root/private/var
	mkdir -p root/lib
	cp obj/libhakios.dylib obj/libhakios.sb.dylib root/lib/
	[ -f obj/libhakios.media.dylib ] && cp obj/libhakios.media.dylib root/lib/     # (as with cpu_test)
	[ -f obj/libhakios.app.dylib ] && cp obj/libhakios.app.dylib root/lib/
	[ -f obj/libhakios.bluetooth.dylib ] && cp obj/libhakios.bluetooth.dylib root/lib/
	[ -f obj/libhakios.commcenter.dylib ] && cp obj/libhakios.commcenter.dylib root/lib/
	[ -f obj/libhakios.locationd.dylib ] && cp obj/libhakios.locationd.dylib root/lib/
	[ -f obj/libhakios.tweaks.dylib ] && cp obj/libhakios.tweaks.dylib root/lib/
	[ -f obj/libhakios.prefs.dylib ] && cp obj/libhakios.prefs.dylib root/lib/
		cp obj/libhakios.hfr.dylib root/lib/
	[ -f obj/libhakios.vtfix.dylib ] && cp obj/libhakios.vtfix.dylib root/lib/
	[ -f obj/libhakios.sydexc.dylib ] && cp obj/libhakios.sydexc.dylib root/lib/
	[ -f obj/libhakios.localstorage.dylib ] && cp obj/libhakios.localstorage.dylib root/lib/
	[ -f obj/libhakios.weatherlog.dylib ] && cp obj/libhakios.weatherlog.dylib root/lib/
	[ -f obj/libhakios.weatherjwt.dylib ] && cp obj/libhakios.weatherjwt.dylib root/lib/
	if [ -n "${STOREFRONT:-}" ]; then
		cp obj/libhakios.mescal.dylib obj/libhakios.fairplay.dylib obj/libhakios.mad.dylib obj/libhakios.installd.dylib root/lib/
		[ -f obj/libhakios.anisette.dylib ] && cp obj/libhakios.anisette.dylib root/lib/
		if [ -z "${STORE_FROM_VAR:-}" ]; then
			cp obj/libhakios.store.dylib root/lib/
		fi
	fi
	if [ -f obj/HakiosAudio ]; then
		mkdir -p root/lib/HakiosAudio.driver
		cp obj/HakiosAudio root/lib/HakiosAudio.driver/
		cp src/audio_plugin.plist root/lib/HakiosAudio.driver/Info.plist
	fi
	if [ -f obj/HakiosMetal ]; then
		mkdir -p root/lib/HakiosMetal.bundle
		if [ "${SLIM_VAR_LIBS:-}" = 1 ]; then
			ln -sf /private/var/hakios/lib/HakiosMetal root/lib/HakiosMetal.bundle/HakiosMetal
		else
			cp obj/HakiosMetal root/lib/HakiosMetal.bundle/
		fi
		cp src/HakiosMetal.plist root/lib/HakiosMetal.bundle/Info.plist
	fi
	if [ -n "${TURNIP:-}" ]; then
		cp obj/libvulkan_freedreno.dylib root/lib/
		cp obj/vk_test root/bin/
		[ -f obj/m2v_test ] && cp obj/m2v_test root/bin/
	fi
	if [ -n "$GL" ]; then
		if [ "${SLIM_VAR_LIBS:-}" = 1 ]; then
			ln -sf /private/var/hakios/lib/libOSMesa.8.dylib root/lib/libOSMesa.8.dylib
		else
			cp obj/libOSMesa.8.dylib root/lib/
		fi
		cp obj/gl_test root/bin/
		if [ -f obj/u2f_test ]; then cp obj/u2f_test root/bin/; fi   # an "if": see the inject.conf loop below
		[ -f obj/air_run ] && cp obj/air_run root/bin/
		[ "$GL" = test ] || cp obj/libhakios.gl.dylib root/lib/
	fi
	# a program is not started with a library that is not there: it would not start at all
	echo "$INJECT" | while read -r library names; do
		# a /redwood/lib library only if it was actually built; any other path (e.g. a tweak loader
		# in /var/jb) as it is, since it lives on the prefix and is there at run time
		case "$library" in
		"") ;;
		# an "if" and not "&& echo": a last line whose library is absent would make the loop,
		# and with it the pipeline and the whole build under set -e, fail -- which is what a tree
		# with only prebuilt/userland in it does, since not every injection library is shipped there
		/redwood/lib/*) if [ -f "root/lib/${library#/redwood/lib/}" ]; then echo "$library $names"; fi ;;
		*) echo "$library $names" ;;
		esac
	done > root/etc/inject.conf
	cp $DARWIN/var.skel root/etc/var.skel              # the directories init creates in /private/var
	# time zones: the template's links go in a circle until the time zone daemon has run (/usr/share/zoneinfo
	# points back into /var); point them at the data that ships with the system, and use this machine's zone
	zone=$(timedatectl show -p Timezone --value 2>/dev/null || true); zone=${zone:-UTC}
	sed -i.bak -e 's|^l\t/usr/share/zoneinfo\t/private/var/db/timezone/zoneinfo$|l\t/usr/share/zoneinfo.default\t/private/var/db/timezone/zoneinfo|' \
		-e "s|^l\t/var/db/timezone/zoneinfo/[^\t]*\t/private/var/db/timezone/localtime\$|l\t/var/db/timezone/zoneinfo/$zone\t/private/var/db/timezone/localtime|" root/etc/var.skel
	rm -f root/etc/var.skel.bak
	# ... and the files of ours it puts there (var/): those under mobile/ belong to the user mobile
	cp -r var root/var
	(cd var && find . -type f | sed 's|^\./||' | sort) | while read -r f; do
		case $f in mobile/*) owner=501 ;; *) owner=0 ;; esac
		printf 'f\t644\t%s\t%s\t/private/var/%s\t/var/%s\n' $owner $owner "$f" "$f"
	done >> root/etc/var.skel
	# mobile's own temporary directory, $HOME/tmp, which Darwin's template does not have: an application of
	# mobile's without a data container of its own keeps its temporary files there -- Sileo, registered from
	# the prefix with the root on the flash, downloads every package and index there, and without it each
	# download ended in "No such file or directory"
	printf 'd\t700\t501\t501\t/private/var/mobile/tmp\n' >> root/etc/var.skel
	# Metal's compiled shader stages (HakiosMetalCA.m: HM_CACHE_DIR): in /var/db so that var_store keeps them (it
	# leaves tmp out), open to every user like tmp, since the window server may not be root
	printf 'd\t1777\t0\t0\t/private/var/db/hakios-metal-cache\n' >> root/etc/var.skel
	if [ -n "${STOREFRONT:-}" ]; then
		printf 'd\t755\t0\t0\t/private/var/hakios\n' >> root/etc/var.skel
		if [ -n "${STORE_FROM_VAR:-}" ]; then
			mkdir -p root/var/hakios
			cp obj/libhakios.store.dylib root/var/hakios/libhakios.store.dylib
			printf 'f\t644\t0\t0\t/private/var/hakios/libhakios.store.dylib\t/var/hakios/libhakios.store.dylib\n' >> root/etc/var.skel
		fi
		store_conf=${STORE_CONF:-HAKIOS_MAKE_TYPES=1;HAKIOS_FAKE_MEDIA_TOKEN=1;HAKIOS_NO_APPSSO=1;HAKIOS_FIX_ICONS=1}
		printf '%s\n' "$store_conf" | tr ';' '\n' > root/var/hakios-store.conf
		printf 'f\t644\t0\t0\t/private/var/hakios-store.conf\t/var/hakios-store.conf\n' >> root/etc/var.skel
		# the loopback anisette daemon and its URL file: without the binary com.hakios.anisetted
		# exits 78 and every loopback request fails with -1004; the plist's PathState also
		# keeps the job unloaded until the URL file exists
		if [ -f obj/redwood_anisetted ]; then
			mkdir -p root/var/hakios/bin root/var/hakios_sapd
			cp obj/redwood_anisetted root/var/hakios/bin/redwood_anisetted
			chmod 755 root/var/hakios/bin/redwood_anisetted
			if [ ! -f root/var/hakios_sapd/anisette_url.txt ]; then
				printf 'http://127.0.0.1:6969\n' > root/var/hakios_sapd/anisette_url.txt
			fi
			chmod 644 root/var/hakios_sapd/anisette_url.txt
			printf 'd\t755\t0\t0\t/private/var/hakios/bin\n' >> root/etc/var.skel
			printf 'd\t755\t0\t0\t/private/var/hakios_sapd\n' >> root/etc/var.skel
			printf 'f\t755\t0\t0\t/private/var/hakios/bin/redwood_anisetted\t/var/hakios/bin/redwood_anisetted\n' >> root/etc/var.skel
			printf 'f\t644\t0\t0\t/private/var/hakios_sapd/anisette_url.txt\t/var/hakios_sapd/anisette_url.txt\n' >> root/etc/var.skel
		fi
		if [ -f obj/redwood_nacd ] && [ "${SLIM_VAR_LIBS:-}" != 1 ]; then
			mkdir -p root/var/hakios/bin
			cp obj/redwood_nacd root/var/hakios/bin/redwood_nacd
			chmod 755 root/var/hakios/bin/redwood_nacd
			printf 'f\t755\t0\t0\t/private/var/hakios/bin/redwood_nacd\t/var/hakios/bin/redwood_nacd\n' >> root/etc/var.skel
		fi
		if [ -f obj/redwood_fpdec ]; then
			mkdir -p root/var/hakios/bin
			cp obj/redwood_fpdec root/var/hakios/bin/redwood_fpdec
			chmod 755 root/var/hakios/bin/redwood_fpdec
			if [ ! -f obj/redwood_anisetted ]; then
				printf 'd\t755\t0\t0\t/private/var/hakios/bin\n' >> root/etc/var.skel
			fi
			printf 'f\t755\t0\t0\t/private/var/hakios/bin/redwood_fpdec\t/var/hakios/bin/redwood_fpdec\n' >> root/etc/var.skel
		fi
	fi
	# the third-party install helper (rc.jobs.apptest5): a list line cannot carry ">> FILE 2>&1",
	# and the /var/jb graft's links have to be replaced by real files before an app can exec
	cp bin/hk-appinstall.sh root/bin/hk-appinstall.sh
	chmod 755 root/bin/hk-appinstall.sh
	# and the copy-under-a-new-id helper (rc.jobs.apptest6): an app the system image already carries
	# is launched from /Applications, read-only; the copy has no twin there
	cp bin/hk-appjb.sh root/bin/hk-appjb.sh
	chmod 755 root/bin/hk-appjb.sh
	# ldid into TrollStore's own MCM container bundle (rc.jobs.tstore)
	cp bin/hk-tsldid.sh root/bin/hk-tsldid.sh
	chmod 755 root/bin/hk-tsldid.sh
	# the LocProbe version in each container, for the update run (rc.jobs.storeupdate)
	cp bin/hk-lpver.sh root/bin/hk-lpver.sh
	chmod 755 root/bin/hk-lpver.sh
	# the crash report and direct-run dump for PPSSPP's launch abort (rc.jobs.ppssppdiag)
	cp bin/hk-ppdiag.sh root/bin/hk-ppdiag.sh
	chmod 755 root/bin/hk-ppdiag.sh
	# the map IPA intake (rc.jobs.mapdiag): install the IPA the host staged and start it
	cp bin/hk-mapipa.sh root/bin/hk-mapipa.sh
	chmod 755 root/bin/hk-mapipa.sh
	# the wrapper that keeps an app's own words under the SpringBoard launch
	cp bin/hk-execwrap.sh root/bin/hk-execwrap.sh
	chmod 755 root/bin/hk-execwrap.sh
	# Sileo Release mirror + one-shot Sileo/TrollStore/TrollApps boot setup
	[ -f sileo-seed.sh ] && cp sileo-seed.sh root/bin/sileo-seed.sh && chmod 755 root/bin/sileo-seed.sh
	[ -f bin/hk-pkgsetup.sh ] && cp bin/hk-pkgsetup.sh root/bin/hk-pkgsetup.sh && chmod 755 root/bin/hk-pkgsetup.sh
	cp ${RC:-rc.launchd} root/etc/rc
	cp ${RC_JOBS:-rc.jobs} root/etc/rc.jobs
	# QUIET=1: launchd's own standard error goes nowhere (src/init.c). It says a few thousand
	# lines about its own business in the first minutes and pushes everything else out of the
	# kernel's log; the daemons keep their own standard error on the console all the same.
	rm -f root/etc/quiet
	[ -n "$QUIET" ] && : > root/etc/quiet
	# the jobs the Darwin launchd will see (/System/Library/LaunchDaemons is a symlink to this directory).
	# With FLASHBOOT=1 the root will be Apple's whole volume on the flash, not the part of it that fits in
	# the system image, so mkjobs.py judges "is this daemon's program there" by the listing of the volume
	# and not by what select-system.py extracted here (--root-volume; seven jobs turn on the difference,
	# fairplayd among them).
	cp com.hakios.demo.plist com.hakios.wifi.plist com.hakios.wifi-keepalive.plist root/LaunchDaemons/
	[ -f root/bin/volte_rtp ] && cp com.hakios.volte-rtp.plist root/LaunchDaemons/
	[ -f root/bin/umi_gnssd ] && cp com.hakios.gnss.plist root/LaunchDaemons/
	if [ -z "$power_scene" ] && [ -f root/bin/hk-pkgsetup.sh ]; then
		cp com.hakios.pkgsetup.plist root/LaunchDaemons/
	fi
	if [ -f root/bin/scname ]; then cp com.hakios.scname.plist root/LaunchDaemons/; fi
	if [ -n "${FAIRPLAYSTUB:-}" ] && [ -f obj/fairplaystub ]; then
		cp obj/fairplaystub root/bin/
		cp com.hakios.fairplaystub.plist root/LaunchDaemons/
	fi
	if [ -n "${STOREFRONT:-}" ]; then
		install -m 0644 com.hakios.sapd.plist root/LaunchDaemons/
		if [ -f obj/redwood_anisetted ]; then
			install -m 0644 com.hakios.anisetted.plist root/LaunchDaemons/
		fi
		if [ -f obj/redwood_nacd ]; then
			install -m 0644 com.hakios.nacd.plist root/LaunchDaemons/
		fi
	fi
	VOLUME=""
	[ -n "$FLASHBOOT" ] && [ -f $DARWIN/rootfs.slt ] && VOLUME="--root-volume $DARWIN/rootfs.slt"
	[ -n "$DARWIN_JOBS" ] && OSLOG=${OSLOG-com.apple.backboardd} ./mkjobs.py ${REST:+--rest} $VOLUME $DARWIN/rootfs root/LaunchDaemons $DARWIN_JOBS
fi
# firmware of the phone's own hardware, where somebody has pulled it from the phone's Android into ../fw-gpu
# (it is the vendor's and never in the repository): the kernel's GPU bring-up, drivers/gpu/hakios.adreno.c, finds it in fw/
if [ -d ../fw-gpu ]; then
	mkdir -p root/fw
	cp ../fw-gpu/* root/fw/
fi
# ... and the image of the Wi-Fi DSP, from /vendor/firmware_mnt/image of the same Android into ../fw-wifi
# (drivers/wifi/hakios.wifi.c; 7.6 MB), with what the radio's firmware is sent once it runs: this phone's
# board data and the regulatory database (image/qca6750 there; 60 and 24 KB)
if [ -f ../fw-wifi/wpss.mdt ]; then
	mkdir -p root/fw
	install -m 0644 ../fw-wifi/wpss.mdt ../fw-wifi/wpss.b0[2-9] root/fw/
	for f in bd_m20gl.elf regdb_xiaomi.bin; do
		[ -f ../fw-wifi/qca6750/$f ] && install -m 0644 ../fw-wifi/qca6750/$f root/fw/
	done
fi
# THYME's QCA6390 has a board-specific firmware directory instead of wpss.mdt.
if [ -d ../fw-wifi/qca6390 ]; then
	mkdir -p root/fw/qca6390
	chmod u+rwx root/fw/qca6390
	cp -R ../fw-wifi/qca6390/. root/fw/qca6390/
	chmod -R u+rwX root/fw/qca6390
fi
# The network the radio is to join: its name on the first line, its passphrase
# on the second. It is local and Git-ignored, and independent of whether the
# separately extracted wpss firmware happens to be present in this checkout.
mkdir -p root/fw
rm -f root/fw/network
# SHARE=1 leaves it out of an image that is going to somebody else.
if [ -z "$SHARE" ] && [ -f ../fw-wifi/network ]; then install -m 0600 ../fw-wifi/network root/fw/network; fi
# ... and the vibration motor's waveforms, the phone's /vendor/firmware/aw8697_haptic.bin, from ../fw-haptic
# (drivers/haptic/hakios.haptic.c, haptic=3; 3.6 KB, the vendor's and not in the repository either)
for f in ../fw-haptic/aw8697_haptic.bin ../fw-haptic/aw8697_rtp_*.bin; do
	[ -f "$f" ] || continue
	mkdir -p root/fw
	install -m 0644 "$f" root/fw/
done
# ... and the boot image the PCIe2 BHI probe hands the SDX55M's PBL
# (devices/thyme/drivers/modem/hakios.thyme_pcie2.c, pcie2_bhi=1; the phone's
# /vendor/firmware_mnt/image/sbl1.mbn in ../fw-modem-sdx55m, 548 KB, the
# vendor's and not in the repository either). Without it the probe's retry
# loop gives up after 30 s and none of the MHI load path runs. The rest of the
# set its Sahara stream asks for -- qdsp6sw.mbn above all -- lives in the
# system image's /fw/modem (SDX55=1, below): this image shares the loader's
# 64 MB with the kernel, and the small ones alone would not fit.
if [ -f ../fw-modem-sdx55m/sbl1.mbn ]; then
	mkdir -p root/fw/modem
	install -m 0644 ../fw-modem-sdx55m/sbl1.mbn root/fw/modem/
fi
# ... and the cameras' register tables (drivers/camera/hakios.camera.c, cam=2 and up), made by tools/camsensor.py out of
# the sensors' module files of Android's camera stack, the phone's /vendor/lib64/camera/com.qti.sensormodule.
# hakios_<maker>_<sensor>_<camera>.bin, in ../fw-camera (the vendor's: neither they nor the tables are in the
# repository): camera-<sensor>.tab
for module in ../fw-camera/com.qti.sensormodule.hakios_*.bin; do
	[ -f "$module" ] || continue
	sensor=$(basename "$module" .bin | sed 's/^com\.qti\.sensormodule\.hakios_[a-z]*_\([a-z0-9]*\)_.*/\1/')
	mkdir -p root/fw
	../tools/camsensor.py "$module" "root/fw/camera-$sensor.tab" >/dev/null
done
# ... and their colour tuning (libhakios.media's processor, src/camera_isp.c), made by tools/camtuning.py out of the
# cameras' tuning files beside them, com.qti.tuned.hakios_<maker>_<sensor>_<camera>.bin: camera-<sensor>.isp
for tuned in ../fw-camera/com.qti.tuned.hakios_*.bin; do
	[ -f "$tuned" ] || continue
	sensor=$(basename "$tuned" .bin | sed 's/^com\.qti\.tuned\.hakios_[a-z]*_\([a-z0-9]*\)_.*/\1/')
	mkdir -p root/fw
	../tools/camtuning.py "$tuned" "root/fw/camera-$sensor.isp" >/dev/null
done
# THYME's module files are named umi_*, which the hakios_* globs above do not
# match. Export the S5KHMX Parameter Parser V2 tables the camera driver reads
# (drivers/camera/hakios.thyme_umi_camera.c, camera-s5khmx-v3/v19.tab).
if [ -f ../fw-camera/com.qti.sensormodule.umi_semco_s5khmx.bin ]; then
	mkdir -p root/fw
	python3 ../devices/thyme/tools/umi-camsensor-v2.py ../fw-camera/com.qti.sensormodule.umi_semco_s5khmx.bin \
		--sensor-version 0x3 --output root/fw/camera-s5khmx-v3.tab >/dev/null
	python3 ../devices/thyme/tools/umi-camsensor-v2.py ../fw-camera/com.qti.sensormodule.umi_semco_s5khmx.bin \
		--sensor-version 0x13 --output root/fw/camera-s5khmx-v19.tab >/dev/null
fi
# ... and the front S5K3T2's one unversioned mode set, as version 0.
if [ -f ../fw-camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin ]; then
	mkdir -p root/fw
	python3 ../devices/thyme/tools/umi-camsensor-v2.py ../fw-camera/com.qti.sensormodule.umi_sunny_s5k3t2.bin \
		--sensor-version 0 --output root/fw/camera-s5k3t2.tab >/dev/null
fi
# ... and the S5KHMX's colour tuning (a Parameter Parser V2.0.0 file):
# camtuning.py reads it too. The /dev/hakios-camera sessions name sensor 1
# "s5khm2sd" (camera_device.c), so the file takes that name.
if [ -f ../fw-camera/com.qti.tuned.thyme_semco_s5khmx_wide.bin ]; then
	mkdir -p root/fw
	../tools/camtuning.py ../fw-camera/com.qti.tuned.thyme_semco_s5khmx_wide.bin \
		root/fw/camera-s5khm2sd.isp >/dev/null
fi
# ... and the front S5K3T2's colour tuning, under the name camera_device.c gives
# sensor 2 ("s5k3t2").
if [ -f ../fw-camera/com.qti.tuned.thyme_sunny_s5k3t2_front.bin ]; then
	mkdir -p root/fw
	../tools/camtuning.py ../fw-camera/com.qti.tuned.thyme_sunny_s5k3t2_front.bin \
		root/fw/camera-s5k3t2.isp >/dev/null
fi
# ... and with ADSP=1 the image of the audio DSP from ../fw-audio. The kernel
# searches both RAM disks before falling back to the mounted /fw. The flash
# recipe stages the image in Boot.
if [ -n "$ADSP" ] && [ -f ../fw-audio/adsp.mdt ]; then
	if [ -z "$flashboot_available" ]; then
		if [ "${ADSP_ROOT_SLIM:-}" = 1 ]; then
			install -m 0644 ../fw-audio/adsp.mdt root/fw/
			for f in ../fw-audio/adsp.b00 ../fw-audio/adsp.b18; do
				[ -f "$f" ] && install -m 0644 "$f" root/fw/
			done
		else
			install -m 0644 ../fw-audio/adsp.mdt ../fw-audio/adsp.b[0-9][0-9] root/fw/
		fi
	fi
	# The DSP's calibration and the speaker amplifiers' protection firmware: the
	# audio stack reads them beside the DSP image in fw/.
	if [ -d ../fw-audio/acdbdata ]; then
		mkdir -p root/fw/acdbdata
		cp -R ../fw-audio/acdbdata/. root/fw/acdbdata/
	fi
	if [ -d ../fw-audio/cs35l41 ]; then
		mkdir -p root/fw/cs35l41
		for f in ../fw-audio/cs35l41/cs35l41-dsp1-spk-prot* ../fw-audio/cs35l41/cs35l41_cal*.bin; do
			[ -f "$f" ] && cp "$f" root/fw/cs35l41/
		done
	fi
fi
# ... and with SLPI=1 the image of the sensor DSP, from the same place into ../fw-slpi
# (drivers/sensor/hakios.thyme_slpi.c): slpi.mdt and slpi.b00 to slpi.b20, about 7.8 MB.
if [ -n "$SLPI" ] && [ -f ../fw-slpi/slpi.mdt ] && [ "${SLIM_VAR_LIBS:-}" != 1 ]; then
	mkdir -p root/fw
	install -m 0644 ../fw-slpi/slpi.mdt ../fw-slpi/slpi.b[0-9][0-9] root/fw/
fi
# ... and the sensor DSP's registry: the phone's Android /vendor/etc/sensors/sns_reg_config and config/,
# and /mnt/vendor/persist/sensors/prox_gain.txt, into ../fw-sensors. The DSP's sensor process reads
# them through the FastRPC reverse tunnel, which drivers/sensor/hakios.thyme_slpi.c serves from fw/sensors.
if [ -d ../fw-sensors ]; then
	mkdir -p root/fw/sensors
	cp -R ../fw-sensors/. root/fw/sensors/
fi
# QCA6390 Bluetooth patch and NVM, from the phone's own vendor partition into ../fw-bluetooth.
# The runtime driver looks for these in fw/qca6390-bt.
if [ -d ../fw-bluetooth ]; then
	mkdir -p root/fw/qca6390-bt
	for f in htbtfw10.tlv htbtfw20.tlv htnv10.bin htnv20.bin; do
		[ -f "../fw-bluetooth/$f" ] || continue
		install -m 0644 "../fw-bluetooth/$f" root/fw/qca6390-bt/
	done
fi
# Firmware that is not there is otherwise silent at build time and speaks only much later, deep in a
# device log -- "adreno: THE GPU IS NOT STARTED: the small image has no fw/a660_gmu.bin" cost a phone
# slot on 19 October 2026. It is the vendor's and never in the repository, so a copy made with bare
# git worktree add has none of it, and neither has one whose tools/new-workspace.sh predates the fw-*
# loop there. Say what went in and what was not there to go in; what each one is for is above.
fwhave= fwnone=
for d in gpu wifi bluetooth haptic camera audio slpi sensors; do
	if [ -d ../fw-$d ]; then fwhave="$fwhave $d"; else fwnone="$fwnone $d"; fi
done
echo "build.sh: fw/: $(ls -1 root/fw 2>/dev/null | wc -l) files from ../fw-*:${fwhave:- none present}${fwnone:+, absent:$fwnone}"
# The images are what somebody would be handed to run this on a second phone, and two of the things
# build.sh puts in them are secrets: the Wi-Fi network's name and passphrase, and the host's own
# private key for ssh. Both are one small file inside 2.5 GB, and nobody would notice either leave.
secrets=
[ -f root/fw/network ] && secrets="$secrets fw/network (the name and passphrase of your Wi-Fi)"
[ -f root/etc/hdb/host_key ] && secrets="$secrets /redwood/etc/hdb/host_key (a private key)"
if [ -n "$secrets" ]; then
	echo "build.sh: this image carries:$secrets"
	echo "build.sh: use a regular scene with SHARE=1 when making an image for others."
fi
# When the Darwin volume on the phone's flash is to become the root (boot-arg root_apfs=ufs_darwin,
# with flashboot.apfs resident; src/init.c, flash_root): an empty directory to hide Darwin's
# NanoLaunchDaemons and LaunchAngels with,
# xpc without launchd.plist (launchd would read that list of all of Darwin's jobs instead of
# LaunchDaemons) and the audio server's plug-in directory with only our device in it.
mkdir -p root/empty root/xpc root/hal
for f in extensions.plist extensions.plist.sig; do
	[ -f $DARWIN/rootfs/System/Library/xpc/$f ] && cp $DARWIN/rootfs/System/Library/xpc/$f root/xpc/
done
[ -d root/lib/HakiosAudio.driver ] && ln -s /redwood/lib/HakiosAudio.driver root/hal/HakiosAudio.driver
# Apple's Bluetooth audio HAL is a vendor component extracted locally from the matching IPSW.
# It stays out of Git and is overlaid with the Hakios driver, rather than modifying system.apfs.
if [ -d ../fw-bt-audio/BTAudioHALPlugin.driver ]; then
	cp -a ../fw-bt-audio/BTAudioHALPlugin.driver root/hal/
fi
# Programs and libraries of more than 4 MB (Turnip, UniXNU's Metal on Vulkan: TURNIP=1, M2V=1) live in the system
# image, in /usr/local/redwood, with a link in their place here: the small image is loaded with the kernel, in the
# 64 MB the loader takes for both (with them it grew from 6.6 to 26 MB). Only those builds move them: a GL-only
# image (the THYME daily driver) keeps libOSMesa and HakiosMetal in the small image and the pinned system image.
if [ -n "${TURNIP:-}${M2V:-}" ]; then
	rm -rf big
	for f in $(cd root && find lib bin -type f -size +4M 2>/dev/null); do
		mkdir -p big/$(dirname $f)
		mv root/$f big/$f
		ln -s /usr/local/redwood/$f root/$f
		echo "build.sh: $f ($(stat -c %s big/$f) bytes) in the system image, /usr/local/redwood/$f"
	done
	[ -d big ] && SYSTEM=1          # (the links point into it: it is made again with them)
fi
# the image: zlib where it saves room (a small file whole in its attribute, as Apple keeps them); fw/
# as it is, which the kernel's drivers use where it lies in memory (drivers/storage/hakios.image.c)
(
	output=root.apfs
	if [ -n "$hdb_state" ]; then
		umask 077
		private_pack=$(mktemp -d .root-pack.XXXXXXXX)
		output="$private_pack/root.apfs"
		trap 'rm -f -- "$output" "$output.spool"; rmdir -- "$private_pack"' EXIT
	fi
	python3 ../tools/apfs/mkapfs.py -z --plain fw --slack "${RAM_ROOT_SLACK:-256}" -o "$output" redwood=root
	if [ -n "$hdb_state" ]; then
		mv -f -- "$output" root.apfs
	fi
)
[ -z "$CHECK" ] || ../tools/apfs/check-image.sh root.apfs redwood=root

# --- the RAM part of a boot off the flash: FLASHBOOT=1 -> flashboot.apfs --------------------------------
# With the Darwin volume on the phone's flash as the root, all that has to come from RAM is what is not
# on it -- the two cryptexes, OS with the dyld shared cache and App -- and what starts the boot: three
# APFS containers back to back in the one resident image. The first, the boot volume, is the root the
# kernel starts from (rd=md0): stage0 as /sbin/launchd mounts the small image on /redwood and runs its
# init, which with boot-arg root_apfs=DEV mounts the volume on /flash, makes it the root and moves the
# boot volume to the volume's /private/preboot, then mounts the second container -- the OS cryptex -- on
# the boot volume's empty Cryptexes/OS and the third -- Apple's App cryptex as it is -- on Cryptexes/App:
# /private/preboot/Cryptexes/OS and App, where the volume's own /System/Cryptexes/OS and App point and
# where Darwin grafts the cryptexes (src/init.c, flash_root; the kernel's apfs takes "/dev/md0,c=1" and
# "c=2", and bsd/vm/vm_unix.c takes a shared cache from Cryptexes/OS). CRYPTEX_IMAGE=FILE:
# Apple's own image of the cryptex as it is instead of this one remade (2.6 GB against 1 GB: too much
# for the phone's memory beside Darwin, not for QEMU's). Upload it with `xl ramdisk userland/flashboot.apfs`.
# CRYPTEXES=flash: the boot volume alone -- the cryptexes are Apple's images as they are on the
# flash, in darwin right after the Darwin volume (../tools/darwin-write.py put them there), and init mounts
# them from there, the same containers 1 and 2 of the root's own device.
if [ -n "$flashboot_available" ]; then
	rm -rf flashboot flashboot.os
	mkdir -p flashboot/sbin flashboot/redwood flashboot/dev flashboot/flash flashboot/Cryptexes/OS flashboot/Cryptexes/App
	BB_HASH=726564776F6F64$(printf '%082d' 0)
	mkdir -p "flashboot/$BB_HASH/usr/local/standalone/firmware/Baseband"
	cp obj/stage0 flashboot/sbin/launchd
	# the OS cryptex, and the shared cache in it, only where this image will carry it:
	# with CRYPTEXES=flash the cryptexes are read from the phone's flash and this tree is
	# built and thrown away unused. The guard ends with the cache: everything after it goes
	# into the boot volume, which every recipe carries, flash cryptexes included
	if [ "$CRYPTEXES" != flash ]; then
		if [ -d $DARWIN/cryptex ]; then linkcopy $DARWIN/cryptex flashboot.os; else mkdir -p flashboot.os; fi
		D=flashboot.os/System/Library/Caches/com.apple.dyld
		mkdir -p $D
		for f in $CACHE/dyld_shared_cache_arm64*; do
			case "$f" in *.symbols) continue ;; esac
			# -f: a cryptex fetched with the cache already in it would otherwise stop the build
			ln -f "$f" $D/
		done
	fi
	# the audio DSP's firmware and the speaker amplifiers' configuration, as in the system image's /fw: the kernel
	# reads the firmware as soon as there is a root (this image, adsp=1), the configuration maybe later -- by then
	# from the Darwin volume's /fw, which src/init.c (flash_root) binds to this
	mkdir -p flashboot/fw
	if [ -f ../fw-audio/adsp.mdt ] && [ "${SLIM_VAR_LIBS:-}" != 1 ]; then
		install -m 0644 ../fw-audio/adsp.mdt ../fw-audio/adsp.b[0-9][0-9] flashboot/fw/
	fi
	if [ -f ../fw-audio/aw882xx_acf.bin ]; then
		mkdir -p flashboot/fw
		cp ../fw-audio/aw882xx_acf.bin flashboot/fw/
	fi
	# the package manager's prefix, when tools/mk-jb.sh has fetched one: /jb of the boot volume, which is
	# /private/preboot/jb once the Darwin volume is the root -- the volume where a rootless jailbreak keeps its
	# Procursus on an iPhone as well; init grafts it onto /var/jb (src/init.c, mount_writable)
	if [ -d ../jb/root/var/jb ]; then
		if [ -z "${NO_JB:-}" ]; then
			cp -a ../jb/root/var/jb flashboot/jb
		fi
		mkdir -p flashboot/jb-rw        # where init mounts the prefix's writable copy (src/init.c)
		# and what Sileo runs from /bin, for init to put over the Darwin volume's /bin (see the system image below)
		mkdir -p flashboot/jb-bin
		for c in $SILEO_BIN; do
			ln -s /var/jb/usr/bin/$c flashboot/jb-bin/$c
		done
		if [ -z "${NO_JB:-}" ]; then
			echo "  the package manager's prefix: $(du -sh flashboot/jb | cut -f1) as /jb of the boot volume"
		else
			echo "  NO_JB=1: keeping jb-rw and jb-bin mount points only"
		fi
	fi
	# apfs_lib decodes compressed firmware from Boot for the early kernel
	# readers. Keep the on-disk representation compressed in the payload.
	python3 ../tools/apfs/mkapfs.py -z -o flashboot.boot.apfs Boot=flashboot | tail -1
	[ -z "$CHECK" ] || ../tools/apfs/check-image.sh flashboot.boot.apfs Boot=flashboot
	# the third container: Apple's App cryptex as it is (10 MB; unpack.sh), for the boot volume's Cryptexes/App
	APP=""
	[ -f $DARWIN/cryptex-app.dmg ] && APP=$DARWIN/cryptex-app.dmg
	if [ "$CRYPTEXES" = flash ]; then
		mv flashboot.boot.apfs flashboot.apfs
	elif [ -n "$CRYPTEX_IMAGE" ]; then
		cat flashboot.boot.apfs "$CRYPTEX_IMAGE" $APP > flashboot.apfs
	else
		python3 ../tools/apfs/mkapfs.py -z -o flashboot.os.apfs OS=flashboot.os | tail -1
		[ -z "$CHECK" ] || ../tools/apfs/check-image.sh flashboot.os.apfs OS=flashboot.os
		cat flashboot.boot.apfs flashboot.os.apfs $APP > flashboot.apfs
		rm -f flashboot.os.apfs
	fi
	rm -rf flashboot flashboot.os flashboot.boot.apfs
	echo "flashboot.apfs: $(( $(stat -c %s flashboot.apfs) / 1048576 )) MB"
fi

# --- the system image -----------------------------------------------------------------------------
if [ -f $DARWIN/system.manifest ] && [ -f $CACHE/dyld_shared_cache_arm64 ] &&
	{ [ ! -f system.apfs ] || [ obj/stage0 -nt system.apfs ] || [ $DARWIN/system.manifest -nt system.apfs ] ||
	  [ $DARWIN/cryptex -nt system.apfs ] || [ $DARWIN/cryptex-app -nt system.apfs ] || [ -n "$SYSTEM" ]; }; then
	# what sysimage/select-system.py has chosen since sysimage/rootfs was extracted is not in it, and would not be
	# in the image either (so it was once with the audio plug-ins and the system's sounds: Darwin found no
	# speaker and played nothing, though our device was there and the kernel's side worked)
	if [ -f $DARWIN/.done-rootfs ] && [ $DARWIN/select-system.py -nt $DARWIN/.done-rootfs ]; then
		echo "build.sh: tools/sysimage/select-system.py has changed since tools/sysimage/rootfs was extracted: run KEEP=1 tools/sysimage/unpack.sh" >&2
		exit 1
	fi
	rm -rf sysroot
	linkcopy $DARWIN/rootfs sysroot                   # hard links or clones: no copies of the 0.5 GB
	chmod 755 sysroot
	# launchd must load our choice of jobs, not all 500 that Darwin has
	rm -rf sysroot/System/Library/LaunchDaemons sysroot/System/Library/NanoLaunchDaemons \
		sysroot/System/Library/LaunchAngels sysroot/System/Library/xpc/launchd.plist
	ln -s /redwood/LaunchDaemons sysroot/System/Library/LaunchDaemons
	mkdir -p sysroot/redwood sysroot/sbin
	# where the kernel mounts the Darwin root container off the phone's flash (boot-arg apfs_volume=):
	# Darwin has no /System/Volumes, and nothing can make a directory in this image once it is built
	mkdir -p sysroot/System/Volumes/Darwin
	# the applications Darwin installs on its first boot are system applications here (see select-system.py)
	if [ -d sysroot/private/var/staged_system_apps ]; then
		mv sysroot/private/var/staged_system_apps/* sysroot/Applications/
		rm -rf sysroot/private/var
	fi
	mv sysroot/sbin/launchd sysroot/sbin/launchd.darwin
	cp obj/stage0 sysroot/sbin/launchd
	# the applications' frame rate: on a phone CoreAnimation holds every process to 60 frames a second unless its
	# bundle says CADisableMinimumFrameDurationOnPhone, which no application of an iPhone X's system does; the panel
	# here runs at 120 (IOMFBDisplayRefresh, MiniIOMobileFramebuffer.cpp). New files, not edits: sysroot's are links
	python3 mkhighrate.py sysroot
	# the audio DSP's firmware, the phone's own from ../fw-audio (never in the repository), where the kernel reads
	# it once the root is mounted (drivers/audio/hakios.adsp.c, adsp=1): 20 MB that do not fit beside GL=1 in the small image
	if [ -f ../fw-audio/adsp.mdt ]; then
		mkdir -p sysroot/fw
		cp ../fw-audio/adsp.mdt ../fw-audio/adsp.b[0-9][0-9] sysroot/fw/
	fi
	# the sensor DSP's firmware (~7.8 MB): lives in /fw of system.apfs so daily-driver boots
	# can run slpi=1 alongside adsp=1 without overflowing the 64 MiB small-image payload budget
	if [ -f ../fw-slpi/slpi.mdt ]; then
		mkdir -p sysroot/fw
		cp ../fw-slpi/slpi.mdt ../fw-slpi/slpi.b[0-9][0-9] sysroot/fw/
	fi
	# MPSS firmware is much too large for the small boot image. Keep it in the system APFS,
	# only when explicitly requested, after checking every loadable segment against this DTB.
	# This stages the files; a separate XNU MPSS driver is still required to start the modem.
	if [ -n "$MODEM" ]; then
		[ -f ../fw-modem/modem.mdt ] || { echo "build.sh: MODEM=1 needs ../fw-modem/modem.mdt" >&2; exit 1; }
		../devices/redwood/tools/modem_firmware.py --dtb ../devices/redwood/prebuilt/device-tree.dtb --firmware-dir ../fw-modem \
			--node /soc/qcom,mss@4080000 >/dev/null
		mkdir -p sysroot/fw
		cp ../fw-modem/modem.mdt ../fw-modem/modem.b[0-9][0-9] sysroot/fw/
		# ... and the firmware partition's image/ (its mcfg configurations and the registry's *.jsn, pulled from
		# the phone's /vendor/firmware_mnt/image into ../fw-modem/image), which the modem reads over TFTP (hakios.mpss.c)
		if [ -d ../fw-modem/image ]; then
			rm -rf sysroot/fw/image && cp -R ../fw-modem/image sysroot/fw/image
		fi
	fi
	# The SDX55M's boot images that its SBL's Sahara stream asks for, qdsp6sw.mbn (the 84 MB AMSS) above all: far too
	# large for the small boot image the loader carries beside the kernel, so SDX55=1 stages the set in the system
	# image's /fw/modem, where the PCIe2 driver reads it (devices/thyme/drivers/modem/hakios.thyme_pcie2.c,
	# pcie2_mhi=1). root.apfs carries sbl1.mbn alone, which the BHI load needs before this volume could be read.
	if [ -n "$SDX55" ]; then
		[ -f ../fw-modem-sdx55m/qdsp6sw.mbn ] || { echo "build.sh: SDX55=1 needs ../fw-modem-sdx55m/qdsp6sw.mbn" >&2; exit 1; }
		mkdir -p sysroot/fw/modem
		for f in ../fw-modem-sdx55m/*.mbn ../fw-modem-sdx55m/efs*.bin ../fw-modem-sdx55m/sec.elf; do
			[ -f "$f" ] || continue
			cp "$f" sysroot/fw/modem/
		done
		# ... and the firmware partition's image/ tree when it is on hand: the carrier
		# configuration (modem_pr/mcfg) the modem reads over TFTP before it leaves OFFLINE.
		# A production build does not hand out /vendor/firmware_mnt, so this comes from a
		# firmware-only package extracted to ../fw-modem/image.  It belongs in this system
		# image and not in root.apfs: the loader's payload window is 63 MiB, kernel and
		# root scene together, and the scene already takes 48.  The driver's TFTP server
		# resolves /readonly/firmware/image/... to /redwood/fw/image/... and then to
		# /fw/image/... here (hakios.thyme_pcie2.c, mhi_tftp_open); /fw/modem is read
		# from this same volume by the Sahara loader.
		if [ -d ../fw-modem/image ]; then
			rm -rf sysroot/fw/image && cp -R ../fw-modem/image sysroot/fw/image
		fi
	fi
	# Apple's Mav17 baseband files (from the user's own iPhone10,3 16.5 IPSW into ../fw-baseband/Mav17,
	# never in git): required by CommCenter's BBUpdater when booting with the baseband bridge (pcie2_mhi=2).
	# Staged at both the plain standalone path and the boot-manifest-hash personalized path (hard-linked).
	if [ -d ../fw-baseband/Mav17 ]; then
		BB_HASH=726564776F6F64$(printf '%082d' 0)
		mkdir -p sysroot/usr/local/standalone/firmware/Baseband/Mav17
		cp -R ../fw-baseband/Mav17/. sysroot/usr/local/standalone/firmware/Baseband/Mav17/
		mkdir -p sysroot/private/preboot/$BB_HASH/usr/local/standalone/firmware/Baseband/Mav17
		linkcopy sysroot/usr/local/standalone/firmware/Baseband/Mav17/. \
			sysroot/private/preboot/$BB_HASH/usr/local/standalone/firmware/Baseband/Mav17/
	fi
	# China Broadnet (PLMN 46015) has no carrier bundle in iPhone10,3 iOS 16.5 (20F66), so CommCenter
	# falls back to Unknown.bundle (empty APNs, no VoLTE/IMS). Map 46015 to Apple's signed CMCC_cn.bundle
	# (same MOCN LTE/VoLTE/IMS architecture; the bridge rewrites APN "cmnet" -> "cbnet" for 46015 SIMs).
	if [ -d "sysroot/System/Library/Carrier Bundles/iPhone/CMCC_cn.bundle" ] &&
	   [ ! -e "sysroot/System/Library/Carrier Bundles/iPhone/46015" ]; then
		ln -s CMCC_cn.bundle "sysroot/System/Library/Carrier Bundles/iPhone/46015"
	fi
	# ... and the speaker amplifiers' configuration, the phone's /vendor/etc/aw882xx_acf.bin (drivers/audio/hakios.speaker.c,
	# for sound=3): Android's own register values, which are not in the repository either
	if [ -f ../fw-audio/aw882xx_acf.bin ]; then
		mkdir -p sysroot/fw
		cp ../fw-audio/aw882xx_acf.bin sysroot/fw/
	fi
	# the package manager's prefix, when tools/mk-jb.sh has fetched one: the Procursus bootstrap with
	# Sileo in it, as /jb. It cannot live at /var/jb in the image -- /private/var is a memory
	# filesystem made afresh at every boot -- so init copies it there (src/init.c, copy_tree).
	if [ -z "${NO_JB:-}" ] && [ -d ../jb/root/var/jb ]; then
		rm -rf sysroot/jb
		cp -a ../jb/root/var/jb sysroot/jb
		# the applications of the prefix are system applications here: LaunchServices builds its
		# database afresh at every boot by walking /Applications, which is how their icons appear
		for app in sysroot/jb/Applications/*.app; do
			[ -d "$app" ] && cp -a "$app" sysroot/Applications/
		done
		# Sileo moves, copies and removes files as root with /bin/mv, /bin/cp, /bin/rm, /bin/mkdir and
		# /bin/chmod -- where a jailbreak with a writable root keeps them -- and Darwin's /bin has df and ps
		# alone: every one of those spawns failed with nothing said, and the package it had downloaded never
		# reached apt's archives ("Unable to fetch some archives"). The prefix's own programs, by those names.
		for c in $SILEO_BIN; do
			ln -sf /var/jb/usr/bin/$c sysroot/bin/$c
		done
		# Sileo invokes apt-get with relative -oDir::State::lists=sileolists/ from cwd="/"; provide /sileolists.
		ln -sfn /var/jb/var/lib/apt/sileolists sysroot/sileolists
		echo "  the package manager's prefix: $(du -sh sysroot/jb | cut -f1) as /jb (init puts it at /var/jb)"
	fi
	# our audio device, where the audio server looks for such plug-ins (and for no others: Apple's are left out)
	mkdir -p sysroot/System/Library/Audio/Plug-Ins/HAL
	ln -s /redwood/lib/HakiosAudio.driver sysroot/System/Library/Audio/Plug-Ins/HAL/HakiosAudio.driver
	# the plug-in Metal opens when the accelerator names it (boot-arg metal=1; without it nothing names this bundle)
	rm -rf sysroot/usr/local/redwood
	[ -d big ] && mkdir -p sysroot/usr/local && cp -a big sysroot/usr/local/redwood
	rm -rf sysroot/usr/local/sapd sysroot/usr/local/sapd-home
	if [ -n "${SAPD_DIR:-}" ]; then
		if [ -x "$SAPD_DIR/sapd-ios" ] && [ -d "$SAPD_DIR/sap-cache/apple-assets-v2" ]; then
			mkdir -p sysroot/usr/local/sapd-home/Library/Caches/ipatool/sap
			cp "$SAPD_DIR/sapd-ios" sysroot/usr/local/sapd
			chmod 755 sysroot/usr/local/sapd
			cp -a "$SAPD_DIR/sap-cache/apple-assets-v2" sysroot/usr/local/sapd-home/Library/Caches/ipatool/sap/
			chmod -R a+rX sysroot/usr/local/sapd-home
			echo "  sapd + SAP cache placed at /usr/local/sapd"
		else
			echo "build.sh: SAPD_DIR=$SAPD_DIR missing sapd-ios or sap-cache/apple-assets-v2; sapd left out" >&2
		fi
	fi
	mkdir -p sysroot/System/Library/Extensions
	[ -d root/lib/HakiosMetal.bundle ] && ln -sfn /redwood/lib/HakiosMetal.bundle sysroot/System/Library/Extensions/HakiosMetal.bundle
	# the OS cryptex: on a device a separate volume grafted at /System/Cryptexes/OS. It holds the dyld
	# shared cache (dyld looks there first) and a few libraries and resources outside the cache.
	mkdir -p sysroot/System/Cryptexes
	if [ -d $DARWIN/cryptex ]; then linkcopy $DARWIN/cryptex sysroot/System/Cryptexes/OS; fi
	# the App cryptex, the same way: Safari's daemons (eight launchd jobs run them from there), its settings and
	# the bundles around it, which the root's links reach (System/Library/PreferenceBundles/MobileSafariSettings.bundle...)
	if [ -d $DARWIN/cryptex-app ]; then linkcopy $DARWIN/cryptex-app sysroot/System/Cryptexes/App; fi
	D=sysroot/System/Cryptexes/OS/System/Library/Caches/com.apple.dyld
	mkdir -p $D
	for f in $CACHE/dyld_shared_cache_arm64*; do
		case "$f" in *.symbols) continue ;; esac     # symbolication data, never mapped
		# -f: a cryptex fetched with the cache already in it would otherwise stop the build
		ln -f "$f" $D/
	done
	# zlib where it saves room, as Apple keeps the root (a small file whole in its attribute): 5.4 GB of
	# files in 2.5 GB, what fits into the phone's RAM beside Darwin
	python3 ../tools/apfs/mkapfs.py -z -o system.apfs System=sysroot,manifest=$DARWIN/system.manifest | tail -1
	[ -z "$CHECK" ] || ../tools/apfs/check-image.sh system.apfs System=sysroot,manifest=$DARWIN/system.manifest
	rm -rf sysroot
fi
