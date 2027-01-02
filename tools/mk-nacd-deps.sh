#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Copyright (c) 2026 GIT-LINCC & contributors
# Upstream: https://github.com/GIT-LINCC/nx789j-hakios-ios26
#
# Reproducibly cross-compiles pure-arm64 (non-PAC, strict W^X mprotect) static
# libraries required by userland/src/redwood_nacd.mm:
#   - libunicorn_arm64.a  (Unicorn Engine 2.1.1, GPL-2.0-or-later, ARM64 target)
#   - libipa_nac_ios.a    (WindySha/iOSStore NAC/AEA/APFS/dyld-cache subset, MIT)
#
# Works on Linux cross-build hosts with pinned upstream commits and zero Apple
# proprietary binaries.

set -euo pipefail

UNICORN_SHA="d568885d64c89db5b9a722f0c1bef05aa92f84ca"   # v2.1.1
IOSSTORE_SHA="9883225cbacb7af257477d009eaa2ef1dda2abba"

OUT_DIR="${NAC_DEPS:-$HOME/hakios-build/nacd-deps}"
STAGE_DIR="${STAGE_DIR:-$OUT_DIR/stage}"
SDK="${IOS_SDK:-$HOME/theos/sdks/iPhoneOS16.5.sdk}"
CC="${CC:-clang}"
CXX="${CXX:-clang++}"
CCTOOLS_BIN="${CCTOOLS_BIN:-$HOME/theos/toolchain/linux/iphone/bin}"
JOBS="${JOBS:-$(nproc)}"

AR="${CCTOOLS_BIN}/llvm-ar"
RANLIB="${CCTOOLS_BIN}/llvm-ranlib"
LIPO="${CCTOOLS_BIN}/lipo"

mkdir -p "$OUT_DIR/lib" "$OUT_DIR/include" "$OUT_DIR/obj/ipa_nac" "$STAGE_DIR"

clone_pinned() {
  local name="$1" url="$2" sha="$3"
  local dir="$STAGE_DIR/$name"
  if [ ! -d "$dir/.git" ]; then
    git clone --filter=blob:none "$url" "$dir"
  fi
  git -C "$dir" checkout --force "$sha"
}

echo "==> [1/3] Checking pinned upstream sources..."
clone_pinned "unicorn-2.1.1" "https://github.com/unicorn-engine/unicorn.git" "$UNICORN_SHA"
clone_pinned "iOSStore" "https://github.com/WindySha/iOSStore.git" "$IOSSTORE_SHA"

echo "==> [2/3] Patching & building Unicorn 2.1.1 (pure arm64 non-PAC strict W^X)..."
UC_SRC="$STAGE_DIR/unicorn-2.1.1"
UC_BUILD="$STAGE_DIR/unicorn-build-arm64"
python3 - "$UC_SRC" <<'PYWX'
import pathlib, sys
root = pathlib.Path(sys.argv[1])
# Enable strict W^X (PROT_READ|PROT_WRITE <-> PROT_READ|PROT_EXEC mprotect) for iOS arm64
tb_gen = root / "qemu/accel/tcg/translate-all.c"
txt = tb_gen.read_text(encoding="utf-8")
if "RW_IOS_STRICT_WX_MPROTECT_V3" not in txt:
    old_prot_a = "int prot = PROT_WRITE | PROT_READ | PROT_EXEC;"
    old_prot_b = "int prot = PROT_READ | PROT_WRITE | PROT_EXEC;"
    new_prot = "int prot = PROT_READ | PROT_WRITE; /* RW_IOS_STRICT_WX_MPROTECT_V3 */"
    if old_prot_a in txt:
        txt = txt.replace(old_prot_a, new_prot, 1)
    elif old_prot_b in txt:
        txt = txt.replace(old_prot_b, new_prot, 1)
    elif "RW_IOS_STRICT_WX_MPROTECT_V2" in txt:
        txt = txt.replace("RW_IOS_STRICT_WX_MPROTECT_V2", "RW_IOS_STRICT_WX_MPROTECT_V3", 1)
    else:
        raise AssertionError("unexpected Unicorn alloc_code_gen_buffer prot line")
    old_guard = "#ifdef HAVE_PTHREAD_JIT_PROTECT\n    tb_exec_unlock(cpu->uc);\n#endif"
    new_guard = "#if defined(HAVE_PTHREAD_JIT_PROTECT) || (defined(__APPLE__) && defined(__aarch64__))\n    tb_exec_unlock(cpu->uc);\n#endif"
    if old_guard in txt:
        txt = txt.replace(old_guard, new_guard, 1)
    elif new_guard not in txt:
        raise AssertionError("unexpected Unicorn tb_gen_code tb_exec_unlock guard")
    if "#elif defined(__APPLE__) && defined(__aarch64__)" not in txt:
        old_else = "#else /* not needed on non-Darwin platforms */"
        assert old_else in txt, "unexpected Unicorn tb_exec_change layout"
        wx_block = """#elif defined(__APPLE__) && defined(__aarch64__)
static bool tb_exec_is_locked(struct uc_struct *uc)
{
    return uc->current_executable;
}

static void tb_exec_change(struct uc_struct *uc, bool executable)
{
    TCGContext *tcg_ctx = uc ? uc->tcg_ctx : NULL;
    if (uc == NULL || tcg_ctx == NULL || tcg_ctx->initial_buffer == NULL) {
        return;
    }
    if (uc->current_executable != executable) {
        int prot = executable ? (PROT_READ | PROT_EXEC) : (PROT_READ | PROT_WRITE);
        if (mprotect(tcg_ctx->initial_buffer, tcg_ctx->initial_buffer_size, prot) != 0) {
            perror("unicorn strict W^X mprotect");
        }
        uc->current_executable = executable;
    }
}
#else /* not needed on non-Darwin platforms */"""
        txt = txt.replace(old_else, wx_block, 1)
    tb_gen.write_text(txt, encoding="utf-8")

cpu_exec = root / "qemu/accel/tcg/cpu-exec.c"
ctxt = cpu_exec.read_text(encoding="utf-8")
old_jmp = "    if (last_tb) {\n        tb_add_jump(last_tb, tb_exit, tb);\n    }"
new_jmp = "    if (last_tb) {\n        tb_exec_unlock(cpu->uc);\n        tb_add_jump(last_tb, tb_exit, tb);\n    }"
if "tb_exec_unlock(cpu->uc);\n        tb_add_jump(" not in ctxt:
    assert old_jmp in ctxt, "unexpected Unicorn cpu-exec.c tb_add_jump layout"
    ctxt = ctxt.replace(old_jmp, new_jmp, 1)
    cpu_exec.write_text(ctxt, encoding="utf-8")
PYWX

if [ ! -s "$OUT_DIR/lib/libunicorn_arm64.a" ] || [ "${FORCE_REBUILD:-0}" = "1" ]; then
  rm -rf "$UC_BUILD"
  IOS_CC="$STAGE_DIR/ios-clang"
  cat > "$IOS_CC" <<EOF
#!/usr/bin/env bash
exec "$CC" -target arm64-apple-ios16.5 -isysroot "$SDK" -B"$CCTOOLS_BIN" "\$@"
EOF
  chmod +x "$IOS_CC"
  cmake -S "$UC_SRC" -B "$UC_BUILD" -G Ninja \
    -DCMAKE_SYSTEM_NAME=Darwin \
    -DCMAKE_SYSTEM_PROCESSOR=arm64 \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_SYSROOT="$SDK" \
    -DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY \
    -DCMAKE_C_COMPILER="$IOS_CC" \
    -DCMAKE_CXX_COMPILER="$CXX" \
    -DCMAKE_AR="$AR" \
    -DCMAKE_RANLIB="$RANLIB" \
    -DCMAKE_C_FLAGS="-target arm64-apple-ios16.5 -O2" \
    -DCMAKE_CXX_FLAGS="-target arm64-apple-ios16.5 -O2" \
    -DUNICORN_ARCH="aarch64" \
    -DBUILD_SHARED_LIBS=OFF \
    -DUNICORN_BUILD_TESTS=OFF \
    -DUNICORN_INSTALL=OFF
  cmake --build "$UC_BUILD" --target unicorn unicorn-common aarch64-softmmu -j "$JOBS"
  rm -f "$OUT_DIR/lib/libunicorn_arm64.a"
  "$AR" -M <<EOF
CREATE $OUT_DIR/lib/libunicorn_arm64.a
ADDLIB $UC_BUILD/libunicorn-static.a
ADDLIB $UC_BUILD/libunicorn-common.a
ADDLIB $UC_BUILD/libaarch64-softmmu.a
SAVE
END
EOF
  "$RANLIB" "$OUT_DIR/lib/libunicorn_arm64.a"
fi
cp -rf "$UC_SRC/include/unicorn" "$OUT_DIR/include/"
"$LIPO" -info "$OUT_DIR/lib/libunicorn_arm64.a" | grep -q "architecture: arm64$"

echo "==> [3/3] Building WindySha/iOSStore NAC static subset (arm64)..."
IOSSTORE_CPP="$STAGE_DIR/iOSStore/app/src/main/cpp"
SRCS=(
  assets/apfs.cpp assets/decmpfs.cpp assets/dyld_cache.cpp assets/dyld_export.cpp
  assets/lzbitmap.cpp assets/lzfse.cpp assets/sap_aea.cpp assets/sap_archive.cpp
  assets/sap_remote.cpp assets/sap_system_os.cpp
  core/bytes.cpp core/compress.cpp core/crypto.cpp core/crypto_aes.cpp
  core/crypto_p256.cpp core/crypto_rsa.cpp core/der.cpp core/error.cpp
  core/fmt.cpp core/fs.cpp core/http.cpp core/io.cpp core/json.cpp
  core/log.cpp core/operation.cpp core/strings.cpp core/timeutil.cpp
  core/url.cpp core/zip.cpp
  emu/unicorn_engine.cpp
  sap/arm64_compat.cpp sap/machfixups.cpp sap/machimage.cpp
  sap/sap_images.cpp sap/sap_machine.cpp sap/sap_prelinked.cpp
  sap/sap_shims.cpp sap/sap_util.cpp
)
OBJS=()
for rel in "${SRCS[@]}"; do
  obj="$OUT_DIR/obj/ipa_nac/${rel//\//_}"
  obj="${obj%.cpp}.o"
  OBJS+=("$obj")
  "$CXX" -target arm64-apple-ios16.5 -isysroot "$SDK" \
    -std=c++20 -O2 -I"$IOSSTORE_CPP" -isystem "$OUT_DIR/include" \
    -c "$IOSSTORE_CPP/$rel" -o "$obj" &
  if [ "$(jobs -r | wc -l)" -ge "$JOBS" ]; then wait -n; fi
done
wait

rm -f "$OUT_DIR/lib/libipa_nac_ios.a"
"$AR" rcs "$OUT_DIR/lib/libipa_nac_ios.a" "${OBJS[@]}"
"$RANLIB" "$OUT_DIR/lib/libipa_nac_ios.a"
"$LIPO" -info "$OUT_DIR/lib/libipa_nac_ios.a" | grep -q "architecture: arm64$"
ln -sfn "$STAGE_DIR/iOSStore" "$OUT_DIR/iOSStore"

echo "DONE: $OUT_DIR/lib/libunicorn_arm64.a + $OUT_DIR/lib/libipa_nac_ios.a"
