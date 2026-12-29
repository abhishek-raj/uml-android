# Sourced by the build scripts. Sets $toolchain, $runtime and PATH.
# The phone uses Termux's compiler with the NDK's headers and libraries, because
# the NDK's own compiler only runs on x86_64. A PC uses the NDK's.
toolchain=${NDK:-${ANDROID_HOME:-$HOME/android-sdk}/ndk/27.2.12479018}/toolchains/llvm/prebuilt/linux-x86_64
runtime=$toolchain/lib/clang/18/lib/linux/aarch64
[[ -d $runtime ]] || { echo "Set NDK to Android NDK r27c (27.2.12479018)." >&2; exit 1; }
phone=false
if [[ $(uname -m) == aarch64 && -n ${PREFIX:-} ]]; then
    phone=true
    export PATH="$PREFIX/bin"
elif [[ $(uname -sm) == 'Linux x86_64' ]]; then
    export PATH="$toolchain/bin:$PATH" TMPDIR=${TMPDIR:-/tmp}
else
    echo "Build in Termux on an ARM64 phone, or on x86_64 Linux." >&2
    exit 1
fi
