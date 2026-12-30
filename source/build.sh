#!/bin/bash
# Builds arm64-v8a.so. Needs clang, lld, llvm, git and a JDK (for jni.h). No NDK required.
set -euo pipefail
cd "$(dirname "$0")"
BIONIC=731631f300090436d7f5df80d50b6275c8c60a93
if [ ! -d bionic ]; then
  git init -q bionic
  git -C bionic remote add origin https://github.com/aosp-mirror/platform_bionic
  git -C bionic sparse-checkout set libc/include libc/kernel/uapi libc/kernel/android
  git -C bionic fetch -q --depth 1 --filter=blob:none origin $BIONIC
  git -C bionic checkout -q FETCH_HEAD
fi
B=bionic/libc; E=encoder; Z=zygisk
J=$(dirname $(find /usr/lib/jvm -name jni.h | head -1)); OUT=arm64-v8a.so
T="--target=aarch64-linux-android33"
I="-nostdlibinc -isystem $B/include -isystem $B/kernel/uapi/asm-arm64 -isystem $B/kernel/uapi -isystem $B/kernel/android/uapi -I$E/include -I$E/src"
F="-O2 -fPIC -fvisibility=hidden -ffunction-sections -fno-stack-protector -mno-outline-atomics -ffp-contract=off -Wall"
mkdir -p obj inc stub; cp -u $Z/zygisk.hpp $J/jni.h $J/linux/jni_md.h inc/; mkdir -p inc/android; 
[ -f inc/android/log.h ] || printf '#pragma once\n#ifdef __cplusplus\nextern "C"\n#endif\nint __android_log_print(int, const char*, const char*, ...) __attribute__((format(printf,3,4)));\n#define ANDROID_LOG_INFO 4\n' > inc/android/log.h
rm -f obj/*.o
for c in $E/src/*.c; do clang $T $F $I -std=c11 -c $c -o obj/$(basename $c .c).o; done
for c in xz/*.c; do clang $T $F $I -Ixz -DXZ_DEC_DYNALLOC -std=gnu11 -c $c -o obj/$(basename $c .c).o; done
clang++ $T $F $I "$@" -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc++ -c finder.cpp -o obj/finder.o
clang++ $T $F $I -Iinc "$@" -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -nostdinc++ -c ssc_module.cpp -o obj/module.o
llvm-nm -u obj/*.o 2>/dev/null | awk '$1=="U"{print $2}' | sort -u > und; llvm-nm --defined-only obj/*.o | awk 'NF==3{print $3}' | sort -u > def; comm -23 und def > imports
gen(){ clang $T -nostdlib -shared -fPIC -Wl,-soname,$1.so -x c - -o stub/$1.so; }
M='^(sin|cos|tan|exp|log|pow|sqrt|floor|ceil|fabs|round|rint|lrint|atan2?|fmod|acos|asin|cosh|exp2|log2|log10|sincos|ldexp)f?$'
grep -E "$M" imports | sed 's/.*/void &(void){}/' | gen libm; echo 'void dl_iterate_phdr(void){}' | gen libdl; echo 'void __android_log_print(void){}' | gen liblog
grep -vE "$M|^dl_iterate_phdr$|^__android_log_print$" imports | sed 's/.*/void &(void){}/' | gen libc
ld.lld -shared -soname libssc.so -z max-page-size=16384 -z defs -z now -z relro -z noexecstack --gc-sections --hash-style=both --build-id -o $OUT obj/*.o stub/liblog.so stub/libm.so stub/libdl.so stub/libc.so
