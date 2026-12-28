# Sourced by the scripts: goes to the repository root and sets the paths of this PC. local.env (ignored by git) overrides them.
cd "$(dirname "${BASH_SOURCE[0]}")/.."
[ -f local.env ] && . ./local.env
export SLY4_LLVM_MINGW SLY4_EBOOT=${SLY4_EBOOT:-work/EBOOT.elf} SLY4_JOBXML=${SLY4_JOBXML:-work/jobxml}
export PATH="$HOME/scoop/shims:$PATH"
RUN_LOCK=${RUN_LOCK:-out/.running}
