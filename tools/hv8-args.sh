#!/usr/bin/env bash
# Shared GN argument construction for every hv8 platform.
#
# Source this file; do not execute it. It provides:
#   hv8_common_args      - the target-independent block (printed by hv8_emit_args)
#   hv8_target_args OS CPU  - the per-platform block
#   hv8_emit_args OS CPU OUT - write a complete args.gn
#
# Why one generator instead of eight args.gn files: a difference between
# platforms must be a deliberate difference. Eight hand-maintained files drift,
# and a drifted flag fails in the worst possible way -- a build that succeeds
# and produces a library with different properties than the other seven.
#
# Every argument below was verified to exist in the pinned checkout, because
# `gn gen` runs with --fail-on-unused-args and an unknown name is a hard error.
# Names that do NOT exist in this V8 (v8_use_snapshot, v8_check_microtasks_scopes,
# v8_enable_slow_asserts, v8_enable_code_comments) are deliberately absent; see
# docs/SIZE.md for what replaced them.

# shellcheck shell=bash

hv8_emit_common_args() {
  cat <<'EOF'
# --- profile -----------------------------------------------------------------
# Release, no debug information anywhere. symbol_level = 0 is what makes the
# shipped artifact ~38 MiB instead of ~56 MiB; the ABI is declared by an export
# table, so stripping cannot remove it (verified by a gate, not assumed).
is_debug = false
is_official_build = true
is_component_build = false
symbol_level = 0
dcheck_always_on = false
# PGO needs a profile from a Chromium bot and is unavailable for a V8-only
# build; leaving it on makes the build fail rather than merely miss an
# optimisation.
chrome_pgo_phase = 0
# ThinLTO over the whole program is the single largest dead-code win: it lets
# the linker drop V8 entry points no embedder can reach.
use_thin_lto = true
# use_icf is deliberately NOT set. Upstream's default already enables it exactly
# where it works -- `use_icf = (is_posix || is_fuchsia) && ... && (use_lld ||
# use_mold)` -- and forcing it on was a real defect: Windows targets are not
# "posix", so upstream leaves it off there, while an explicit `use_icf = true`
# made GN emit the GNU-style flag into an lld-link command line and the DLL link
# failed with:
#
#   lld-link: error: ignoring unknown argument '-Wl,--icf=all'
#
# The lesson is the same one that produced this file: a platform difference must
# be a deliberate difference, and re-stating a default that is already
# platform-aware is a way to introduce one by accident.
# Clang modules precompile <system> without exceptions, which the nanobind
# binding needs; disabling them costs only compile time here.
use_clang_modules = false

# --- anti-detection surface: nothing here may be turned off ----------------
# These are the features a fingerprinting probe observes. Each one is also the
# difference between emulating a browser environment and merely executing
# JavaScript, so they are not size levers. See docs/SIZE.md section 3.
#
# i18n: Intl.DateTimeFormat / Collator / NumberFormat are high-frequency probes,
# and their presence/behaviour is checked more often than almost anything else.
# The cost is addressed by trimming ICU *data*, never by disabling ICU.
v8_enable_i18n_support = true
# WebAssembly: Turnstile, Akamai and friends ship their probes as Wasm, so a
# missing WebAssembly global is a fatal syntax error, not a size saving.
v8_enable_webassembly = true
# Turbofan: without it there is no JIT, which breaks CPU-bound proof-of-work and
# changes floating-point results. V8 asserts Wasm requires Turbofan or Drumbrake,
# so disabling it also breaks the WebAssembly requirement above.
v8_enable_turbofan = true
# v8_enable_maglev is deliberately NOT set here, for the same reason as
# v8_enable_pointer_compression below: upstream's default is architecture-aware
# and forcing it broke the ia32 targets.
#
#   v8_enable_maglev = v8_enable_turbofan &&
#       (v8_current_cpu == "arm" || v8_current_cpu == "x64" ||
#        v8_current_cpu == "arm64" || v8_current_cpu == "s390x" ||
#        v8_current_cpu == "ppc64" || v8_current_cpu == "riscv64" ||
#        v8_current_cpu == "loong64")
#
# "x86" is absent because Maglev has no 32-bit port: v8/src/codegen/ia32/
# interface-descriptors-ia32-inl.h contains no Maglev descriptors at all, so
# forcing it on fails with
#
#   error: inline function
#   'MaglevOptimizeCodeOrTailCallOptimizedCodeSlotDescriptor::FlagsRegister'
#   is not defined [-Werror,-Wundefined-inline]
#
# On the six 64-bit targets the default is true anyway, so the tiering ladder a
# probe can observe is unchanged where Maglev actually exists.
# Temporal: present in current browsers; its absence is detectable by feature
# probing.
v8_enable_temporal_support = true
# v8_enable_pointer_compression is deliberately NOT set here.
#
# Upstream computes it PER TOOLCHAIN from that toolchain's v8_current_cpu
# (v8/gni/v8.gni):
#
#   v8_enable_pointer_compression =
#       v8_current_cpu == "arm64" || v8_current_cpu == "x64" ||
#       v8_current_cpu == "loong64"
#
# Forcing it globally was a real defect that cost two long build cycles and
# broke the ia32 targets two different ways:
#
#  1. Set to true (as this file originally did): the ia32 target cannot compress
#     pointers at all -- v8-internal.h asserts "Pointer compression can be
#     enabled only for 64-bit architectures", and kPtrComprCageReservationSize
#     fails its constant-expression check with "shift count 32 >= width of type
#     'size_t' (aka 'unsigned int')".
#
#  2. Set to false for x86 only: that fixed ia32 but ALSO applied to the x64
#     generator toolchain (the arg is global, not per-toolchain), flipping its
#     TAGGED_SIZE_8_BYTES to true while ia32's stayed false, and Torque's offset
#     assertions failed with "expression evaluates to '16 == 12'".
#
# Leaving it alone satisfies both at once: the x64 generator gets true (so
# TAGGED_SIZE_8_BYTES is false there, matching ia32, which is false because it is
# not 64-bit), and ia32 gets false, which is the only value it can accept.
#
# For the six 64-bit targets this changes nothing: the default is already true,
# so official heap layout and object sizes are preserved.

# --- diagnostics and tooling: removed, and unobservable from JavaScript -----
# Each of these only affects what a developer can inspect (disassembly, debugger
# attach, postmortem metadata, ETW stacks). None of them can change what a
# script observes, so unlike the block above there is nothing for a detector to
# notice.
v8_enable_disassembler = false
v8_enable_gdbjit = false
v8_enable_vtunejit = false
v8_postmortem_support = false
v8_enable_debug_code = false
v8_enable_object_print = false
v8_enable_verify_heap = false
v8_enable_runtime_call_stats = false
v8_enable_test_features = false
# Handle zapping fills freed handle slots with a pattern; it is a debugging aid
# that costs time on every GC.
v8_enable_handle_zapping = false

# --- linking -----------------------------------------------------------------
# v8_monolithic is what makes a single self-contained archive; the two companion
# flags are mandatory rather than optional (both asserted in v8/BUILD.gn):
#   * v8_monolithic_for_shared_library: V8's default TLS is "local-exec", which
#     lld rejects inside a shared library ("relocation R_X86_64_TPOFF32 cannot be
#     used with -shared"). This hides thread_local behind a call so the library
#     relocates. Without it the .so link simply fails.
#   * v8_use_external_startup_data = false: v8_monolithic asserts the snapshot is
#     embedded, and this also removes the //v8:external_startup_data conflict
#     with //gin. The embedded snapshot is what gives millisecond context
#     creation and the official builtin initialisation order -- the same
#     property that makes builtin prototypes look untouched to a probe.
v8_monolithic = true
v8_monolithic_for_shared_library = true
v8_use_external_startup_data = false

# V8 would otherwise link Chromium's tracing backend: 330 of 1553 link inputs
# (17.5 MiB) and none of it reachable from JavaScript. Pure host-side tracing,
# so no script can observe its absence.
v8_use_perfetto = false

# --- ICU data ----------------------------------------------------------------
# There is no `icudtl.dat` beside a static archive, so the data must live inside
# the library, which is what ICU_UTIL_DATA_STATIC selects. Note both flags mean
# the opposite of their names: use_data_file = false means "do not load an
# external file", stub_data = false means "do not link an empty placeholder".
# Together they make V8 link ICU's generated data assembly (v8/BUILD.gn:7243
# depends on $v8_icu_path:icudata).
icu_use_data_file = false
icu_use_stub_data = false

# Which dataset that assembly contains is NOT an arg: third_party/icu/BUILD.gn
# hardcodes data_dir from the platform (android/ios/chromeos/minicronet/common).
# tools/icu-build.sh runs before gn gen and patches that file so the minicronet
# branch is selected and third_party/icu/minicronet/icudtl.dat is used. The
# directory name is a Chromium/Cronet convention; its content is whatever that
# script generated, and it is hv8's own data.

# --- platform plumbing (irrelevant to a V8-only target, kept off) ------------
use_remoteexec = false
use_reclient = false
use_siso = false
use_ozone = false
use_glib = false
use_gio = false
use_udev = false
use_aura = false
is_cfi = false
EOF
}

# 32-bit x86 targets REQUIRE a 32-bit runtime on the build host.
#
# There is no args.gn workaround, and this comment records the three that were
# tried so nobody repeats them. The requirement is structural: V8's startup
# snapshot is PRECOMPILED MACHINE CODE, so the tool that produces it must run on
# (or emit for) the target instruction set. For an x86 target V8 therefore builds
# its generators -- bytecode_builtins_list_generator, gen-regexp-special-case,
# torque, mksnapshot -- as 32-bit binaries and executes them
# (v8/gni/snapshot_toolchain.gni picks "clang_x86" when v8_current_cpu is "x86").
#
# Without a 32-bit loader the failure is:
#
#   FileNotFoundError: './clang_x86/bytecode_builtins_list_generator'
#
# which is misleading: the file exists and is a valid ELF 32-bit executable
# (verified for both targets: "ELF 32-bit LSB pie executable, Intel 80386,
# interpreter /lib/ld-linux.so.2"). The kernel simply cannot start it.
#
# Approaches tried and rejected, in order of how far they got:
#
#  1. v8_snapshot_toolchain = "//build/toolchain/linux:clang_x64"
#     Generators become runnable x64 binaries and the build advances to
#     ~1129/1179, then dies compiling the snapshot:
#
#       gen/v8/embedded.S:5028: error: register %rbp is only available in
#       64-bit mode
#
#     because x64 mksnapshot emitted x64 code for a 32-bit target. This is the
#     same reason V8 ships clang_x64_v8_arm64 (runs on x64, emits ARM64) but has
#     no clang_x64_v8_x86: the x86 code path is not selectable that way.
#
#  2. Same override plus forcing pointer compression off, to line up
#     TAGGED_SIZE_8_BYTES. Still fails: the snapshot ISA problem above is
#     independent of heap layout.
#
#  3. v8_enable_maglev = true / v8_enable_pointer_compression = true forced
#     globally. Both broke ia32 on their own terms -- Maglev has no 32-bit port
#     (no Maglev descriptors in v8/src/codegen/ia32/) and pointer compression is
#     asserted 64-bit only ("Pointer compression can be enabled only for 64-bit
#     architectures"). Both are now left at V8's architecture-aware defaults.
#
# The fix is the documented host dependency:
#   sudo apt-get install libc6-i386 lib32stdc++6
#
# tools/setup-toolchain.sh reports whether it is present, and build-all.sh refuses
# the two x86 targets with that command rather than letting them fail obscurely.

hv8_emit_target_args() {
  local os=$1 cpu=$2
  printf 'target_os = "%s"\n' "$os"
  printf 'target_cpu = "%s"\n' "$cpu"

  case "$os-$cpu" in
    linux-x64 | linux-arm64)
      # Chromium's linux sysroot is what makes the library load on a stock
      # distro older than this build host; without it the build quietly picks up
      # this machine's glibc and the artifact fails at load time elsewhere.
      printf 'use_sysroot = true\n'
      ;;
    linux-x86)
      printf 'use_sysroot = true\n'
      # No arch-specific overrides: see the note above. V8's defaults are the
      # only values ia32 accepts, and forcing anything here also perturbs the
      # host generator toolchain.
      ;;
    win-x64 | win-arm64)
      # Let the LLD driver use the sealed Windows SDK that xwin extracted.
      printf 'use_lld = true\n'
      ;;
    win-x86)
      printf 'use_lld = true\n'
      # See linux-x86: no arch-specific overrides on purpose.
      ;;
    mac-x64)
      printf '# macOS is cross-compiled from Linux, so the SDK must be pinned:\n'
      printf '# Chromium refuses to use a system Xcode when the host is not a Mac.\n'
      printf 'use_system_xcode = false\n'
      # ThinLTO + -fwhole-program-vtables lets the compiler skip vtable emission
      # for types it believes are fully visible (build/config/compiler/BUILD.gn),
      # but the default link runs at -Wl,--lto-O0 where no cross-module analysis
      # happens. ld64's -dead_strip then drops the weak vtable while references
      # remain: "undefined symbol: vtable for OwningExternalStringResourceImpl".
      # Linux and Windows are unaffected because --gc-sections keeps referenced
      # weak symbols, so this stays a macOS-only, verified-by-link exception.
      printf 'use_thin_lto = false\n'
      printf 'enable_dsyms = false\n'
      ;;
    mac-arm64)
      printf 'use_system_xcode = false\n'
      printf 'use_thin_lto = false\n'
      printf 'enable_dsyms = false\n'
      ;;
    *)
      printf 'hv8-args: unknown target %s-%s\n' "$os" "$cpu" >&2
      return 1
      ;;
  esac
}

hv8_emit_args() {
  local os=$1 cpu=$2 out=$3
  mkdir -p "$out"
  {
    printf '# Generated by tools/build-core-template.sh -- do not edit.\n'
    printf '# Target: %s-%s\n' "$os" "$cpu"
    printf '#\n'
    printf '# The common block is written first and the target block second, so a\n'
    printf '# per-target override is the last assignment and wins. GN takes the last\n'
    printf '# assignment in this file; ordering it the other way left mac targets\n'
    printf '# asserting both use_thin_lto = false and use_thin_lto = true.\n\n'
    hv8_emit_common_args
    printf '\n# --- target-specific overrides for %s-%s ---\n' "$os" "$cpu"
    hv8_emit_target_args "$os" "$cpu" || return 1
  } >"$out/args.gn"
}
