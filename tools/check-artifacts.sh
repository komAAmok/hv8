#!/usr/bin/env bash
set -Eeuo pipefail

# Audits a built artifact: strips it, then verifies the properties the project
# actually cares about -- no leaked build-host paths, no debug surface, and the
# anti-detection features still present -- and reports sizes.
#
# WHY THIS IS A GATE AND NOT A REPORT
# -----------------------------------
# Every check here corresponds to a defect that is invisible in a successful
# build:
#   * A leaked absolute path in .debug_* or .comment names the developer's
#     machine in a shipped binary.
#   * http://v8.dev/docs style assertion strings ("Check failed:", "DCHECK")
#     reveal an instrumented engine to a fingerprinting probe.
#   * A missing Intl or WebAssembly is a fatal detection, and it is silent: the
#     library links and runs fine right up to the first probe that asks.
# A build that "succeeded" is not evidence for any of these.
#
# USAGE
#   tools/check-artifacts.sh [--out DIR] [--target NAME] [--no-strip]
#                            [--allow-missing] [--static] [--json]

ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
source "$ROOT_DIR/tools/core-paths.sh"

OUT_DIR=''
TARGET=''
DO_STRIP=1
ALLOW_MISSING=0
CHECK_STATIC=0
JSON=0

usage() {
  sed -n '/^# USAGE/,/^$/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
  exit "${1:-0}"
}

while [[ $# -gt 0 ]]; do
  case $1 in
    --out) OUT_DIR=$2; shift 2 ;;
    --target) TARGET=$2; shift 2 ;;
    --no-strip) DO_STRIP=0; shift ;;
    --allow-missing) ALLOW_MISSING=1; shift ;;
    --static) CHECK_STATIC=1; shift ;;
    --json) JSON=1; shift ;;
    -h | --help) usage 0 ;;
    *) printf 'check-artifacts: unknown argument: %s\n' "$1" >&2; usage 1 ;;
  esac
done

CHROMIUM_SRC=$(resolve_chromium_src)
TOOLS=$CHROMIUM_SRC/third_party/llvm-build/Release+Asserts/bin
STRIP=$TOOLS/llvm-strip
READELF=$TOOLS/llvm-readelf
READOBJ=$TOOLS/llvm-readobj
NM=$TOOLS/llvm-nm
SIZE_TOOL=$TOOLS/llvm-size

[[ -n $OUT_DIR ]] || {
  printf 'check-artifacts: --out is required\n' >&2
  exit 1
}
[[ -d $OUT_DIR ]] || {
  printf 'check-artifacts: no such output directory: %s\n' "$OUT_DIR" >&2
  exit 1
}
[[ -n $TARGET ]] || TARGET=$(basename "$OUT_DIR")

failures=0
warnings=0

fail() {
  printf '  FAIL %s\n' "$*" >&2
  failures=$((failures + 1))
}
warn() {
  printf '  WARN %s\n' "$*"
  warnings=$((warnings + 1))
}
ok() { printf '  ok   %s\n' "$*"; }

# Collect the artifacts this target could have produced. Which one exists is a
# function of the platform, so all are probed rather than branching on a name.
artifacts=()
for cand in libhv8.so libhv8.dylib hv8.dll; do
  [[ -f $OUT_DIR/$cand ]] && artifacts+=("$OUT_DIR/$cand")
done
if [[ ${#artifacts[@]} -eq 0 ]]; then
  if [[ $ALLOW_MISSING == 1 ]]; then
    printf 'check-artifacts: %s: no shared library present (allowed)\n' "$TARGET"
    exit 0
  fi
  printf 'check-artifacts: %s: no libhv8.so / libhv8.dylib / hv8.dll in %s\n' \
    "$TARGET" "$OUT_DIR" >&2
  exit 1
fi

printf '\n=== %s ===\n' "$TARGET"
# ---------------------------------------------------------------------------
# 0. The artifact is for the TARGET, not for the host.
#
# This is the only check a cross build cannot make by running the code, and it
# matters most: a link that silently used the host toolchain produces a library
# that passes every other check here and then fails to load on the target.
# readelf reads the header, which needs no execution.
# ---------------------------------------------------------------------------
check_arch() {
  local artifact=$1 want_cpu got
  case $TARGET in
    *-x86_64) want_cpu='Advanced Micro Devices X86-64' ;;
    *-x86)    want_cpu='Intel 80386' ;;
    *-arm64)  want_cpu='AArch64' ;;
    *) return 0 ;;
  esac
  [[ -x $READELF ]] || return 0
  got=$("$READELF" --file-header "$artifact" 2>/dev/null | grep 'Machine:' || true)
  [[ -n $got ]] || return 0
  if [[ $got != *"$want_cpu"* ]]; then
    printf '  ARCH MISMATCH %s: want %s, header says: %s\n' \
      "$(basename "$artifact")" "$want_cpu" "$got" >&2
    return 1
  fi
  printf '  arch %s: %s\n' "$(basename "$artifact")" "$want_cpu"
  return 0
}

arch_failures=0
for artifact in "${artifacts[@]}"; do
  check_arch "$artifact" || arch_failures=$((arch_failures + 1))
done
if [[ $arch_failures -gt 0 ]]; then
  printf 'check-artifacts: %s FAILED: %s artifact(s) built for the wrong target\n' \
    "$TARGET" "$arch_failures" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# 1. Strip.
#
# --strip-unneeded removes the symbol table, which is roughly a third of an
# unstripped V8 build and useless in a release artifact. It cannot remove the
# exported ABI, which is declared by a version script / .def / exported symbols
# list and therefore lives in the dynamic symbol table.
# ---------------------------------------------------------------------------
if [[ $DO_STRIP == 1 ]]; then
  if [[ -x $STRIP ]]; then
    for artifact in "${artifacts[@]}"; do
      before=$(stat -c%s "$artifact")
      "$STRIP" --strip-unneeded "$artifact" 2>/dev/null || true
      after=$(stat -c%s "$artifact")
      printf '  strip %s: %s -> %s bytes (-%s%%)\n' "$(basename "$artifact")" \
        "$before" "$after" "$(awk "BEGIN{if($before>0)printf \"%.1f\", ($before-$after)*100/$before; else print 0}")"
    done
  else
    warn "no llvm-strip at $STRIP; artifact is unstripped"
  fi

  # Remove .comment, which records the exact compiler build strings:
  #   clang version 24.0.0git (...20e97c4b...)
  #   Linker: LLD 24.0.0 (...)
  #   rustc version 1.99.0-nightly (...)
  # None of it is needed at load time, and it names the toolchain revision the
  # binary was built with, which is a build-fingerprint a probe could match
  # against a known Chromium build. Removing it does not touch .dynsym, so the
  # exported ABI is unaffected -- verified by the export count below, which is
  # checked AFTER this step.
  OBJCOPY=${STRIP%llvm-strip}/llvm-objcopy
  if [[ -x $OBJCOPY ]]; then
    for artifact in "${artifacts[@]}"; do
      if "$OBJCOPY" --remove-section=.comment "$artifact" 2>/dev/null; then
        :
      else
        # A section the file does not have is not an error worth failing on.
        :
      fi
    done
  fi
fi

for artifact in "${artifacts[@]}"; do
  name=$(basename "$artifact")
  printf '\n  -- %s --\n' "$name"

  # -------------------------------------------------------------------------
  # 2. Build-host path leakage.
  #
  # A shipped binary must not name the machine it was built on. The build tree
  # path appears in DWARF and in .comment, and it is the kind of detail that
  # makes a binary attributable.
  # -------------------------------------------------------------------------
  if command -v strings >/dev/null 2>&1; then
    leaks=0
    # HOME is optional: with it unset, `set -u` aborted the audit here and the
    # FOUR checks after this one never ran -- so a build with a leaked path also
    # silently skipped the Intl, WebAssembly and export-table gates. An empty
    # pattern would match every line, so it is filtered out rather than passed
    # through.
    patterns=("$CHROMIUM_SRC" "chromium/src" "/out/Hv8-" "$ROOT_DIR")
    [[ -n ${HOME:-} ]] && patterns+=("$HOME")
    for pattern in "${patterns[@]}"; do
      n=$(strings -a "$artifact" 2>/dev/null | grep -F -c -- "$pattern" || true)
      if [[ $n -gt 0 ]]; then
        fail "$n occurrences of build-host path \"$pattern\""
        leaks=$((leaks + 1))
      fi
    done
    [[ $leaks -eq 0 ]] && ok "no build-host path leakage"
  fi

  # -------------------------------------------------------------------------
  # 3. Debug and assertion surface.
  #
  # These strings only exist in an instrumented build. Their presence tells a
  # probe that it is not talking to a stock engine.
  # -------------------------------------------------------------------------
  # Only patterns that indicate an INSTRUMENTED build are fatal. Generic phrases
  # are reported instead, because they legitimately survive in release builds:
  #
  #   "CSA_DCHECK failed" comes from Runtime_AbortCSADcheck in
  #   v8/src/runtime/runtime-test.cc, which is compiled in unconditionally and
  #   reachable from the Wasm path. Verified by inspecting the call site, not
  #   assumed: it is NOT gated on v8_enable_test_features (which is false here).
  #
  # A false positive in a gate is worse than no gate, because it teaches the
  # reader to ignore the check.
  if command -v strings >/dev/null 2>&1; then
    strings_dump=$(strings -a "$artifact" 2>/dev/null || true)
    for pattern in "Fatal error in , line 0" "--debug-code" \
      "VERIFY_HEAP" "v8_enable_slow_asserts"; do
      n=$(printf '%s\n' "$strings_dump" | grep -F -c -- "$pattern" || true)
      if [[ $n -gt 0 ]]; then
        fail "$n occurrences of \"$pattern\": this build has debug instrumentation"
      fi
    done
    n=$(printf '%s\n' "$strings_dump" | grep -F -c -- "CSA_DCHECK failed" || true)
    if [[ $n -gt 0 ]]; then
      printf '  note CSA_DCHECK string present (%s): release-code path in runtime-test.cc, not an artifact\n' "$n"
    fi
  fi

  # -------------------------------------------------------------------------
  # 4. Anti-detection features must be present.
  #
  # This is the regression gate for the white-list: a future flag change that
  # turns off Intl or WebAssembly would otherwise pass every other check here,
  # because nothing about the build would fail.
  # -------------------------------------------------------------------------
  if command -v strings >/dev/null 2>&1; then
    # `grep -q` exits as soon as it matches, which sends SIGPIPE to `strings`;
    # under `set -o pipefail` that makes the PIPELINE fail with 141 and every
    # feature reads as missing. Measured: this reported Intl.DateTimeFormat,
    # Intl.NumberFormat, Intl.Collator, WebAssembly and TurboFan all absent from
    # a library that contains 126, 364, 154, 219 and 67 occurrences of them.
    #
    # Counting instead of -q avoids the early exit, so nothing is signalled and
    # pipefail sees a clean pipeline.
    check_present() {
      local needle=$1 label=$2 n
      n=$(strings -a "$artifact" 2>/dev/null | grep -cF -- "$needle" || true)
      if [[ ${n:-0} -gt 0 ]]; then
        ok "$label present"
      else
        fail "$label MISSING (\"$needle\" not found) -- a probe would detect this"
      fi
    }
    check_present "DateTimeFormat" "Intl.DateTimeFormat"
    check_present "NumberFormat" "Intl.NumberFormat"
    check_present "Collator" "Intl.Collator"
    check_present "WebAssembly" "WebAssembly"
    check_present "TurboFan" "TurboFan (JIT)"
  fi

  # -------------------------------------------------------------------------
  # 5. Export table intact after stripping.
  #
  # Stripping a library whose ABI lives only in the symbol table silently
  # produces an empty export list, which fails at load time on the consumer.
  # -------------------------------------------------------------------------
  # Each platform declares the same ABI through a different mechanism, so each
  # needs its own reader: a version script and .dynsym on Linux, a .def and the
  # PE export directory on Windows, an exported-symbols list and the Mach-O load
  # commands on macOS. Checking only the ELF case would leave two thirds of the
  # matrix with no protection against the failure this gate exists for -- a
  # silently empty export table, which only shows up at load time on the
  # consumer's machine.
  if [[ -x $READOBJ ]]; then
    case $name in
      libhv8.so)
        expected=$("$READELF" --dyn-syms -W "$artifact" 2>/dev/null | grep -c 'hv8_' || true)
        declared=$(grep -cE '^\s+hv8_' "$ROOT_DIR/core/exports/hv8.lds" 2>/dev/null || printf '0')
        ;;
      hv8.dll)
        expected=$("$READOBJ" --coff-exports "$artifact" 2>/dev/null | grep -cE 'Name: hv8_' || true)
        declared=$(grep -cE '^\s+hv8_' "$ROOT_DIR/core/exports/hv8.def" 2>/dev/null || printf '0')
        ;;
      libhv8.dylib)
        # llvm-nm -g lists only external symbols, which for a dylib linked with
        # -exported_symbols_list is exactly the exported set. llvm-readobj has no
        # --macho-export-trie in this LLVM (checked: its Mach-O options are
        # data-in-code, dysymtab, indirect-symbols, linker-options, segment,
        # target-triple, version-min), so it cannot read the export trie.
        expected=$("$NM" -g --defined-only "$artifact" 2>/dev/null | grep -cE '_?hv8_' || true)
        declared=$(grep -cE '^_?hv8_' "$ROOT_DIR/core/exports/hv8.exports" 2>/dev/null || printf '0')
        ;;
      *)
        expected=0
        declared=0
        ;;
    esac

    if [[ $declared -gt 0 ]]; then
      if [[ $expected -ge $declared ]]; then
        ok "$expected exported hv8 symbols (>= $declared declared)"
      else
        fail "$expected exported hv8 symbols, expected at least $declared (reader: ${name##*.})"
      fi
    else
      warn "no export declaration found for $name; cannot verify the ABI"
    fi
  elif [[ -z $expected ]]
  then
    fail "no reader available to verify the export table of $name"
  fi

  # -------------------------------------------------------------------------
  # 6. Size.
  # -------------------------------------------------------------------------
  size=$(stat -c%s "$artifact")
  printf '  size %s: %s bytes (%.1f MiB)\n' "$name" "$size" \
    "$(awk "BEGIN{printf \"%.1f\", $size/1048576}")"
done

# ---------------------------------------------------------------------------
# 7. The static archive, when asked for.
#
# This is the artifact the pipeline exists to produce. It is much larger than a
# shared library because nothing has been linked or dead-stripped yet, so it has
# its own expectation rather than sharing the library's.
# ---------------------------------------------------------------------------
if [[ $CHECK_STATIC == 1 ]]; then
  archive=$(find "$OUT_DIR/obj" -name 'libv8_monolith.a' -o -name 'v8_monolith.lib' 2>/dev/null | head -1)
  if [[ -n $archive ]]; then
    size=$(stat -c%s "$archive")
    printf '\n  static %s: %s bytes (%.1f MiB)\n' "$(basename "$archive")" "$size" \
      "$(awk "BEGIN{printf \"%.1f\", $size/1048576}")"
    if [[ $size -lt 1048576 ]]; then
      fail "static archive is implausibly small ($size bytes); the build did not link V8"
    fi
  else
    warn "no v8_monolith archive under $OUT_DIR/obj"
  fi
fi

printf '\n'
if [[ $failures -gt 0 ]]; then
  printf 'check-artifacts: %s FAILED, %s warnings: %s\n' "$failures" "$warnings" "$TARGET" >&2
  exit 1
fi
printf 'check-artifacts: %s OK (%s warnings)\n' "$TARGET" "$warnings"
