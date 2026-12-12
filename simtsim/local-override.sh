# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
# SPDX-License-Identifier: Apache-2.0

formosa_load_simtsim_override() {
  [[ -n ${FORMOSA_SIMTSIM_PREFIX:-} ]] || return 0
  FORMOSA_SIMTSIM_PREFIX="$(realpath "$FORMOSA_SIMTSIM_PREFIX")" || return 1
  export FORMOSA_SIMTSIM_PREFIX
  local file
  for file in include/simtsim/real.h lib/libsimtsim_real.so lib/cmake/simtsim/SimtsimConfig.cmake; do
    if [[ ! -f $FORMOSA_SIMTSIM_PREFIX/$file ]]; then
      log_error "local SIMTSim is missing $file: $FORMOSA_SIMTSIM_PREFIX"
      return 1
    fi
  done
  formosa_override_warning SIMTSIM "$FORMOSA_SIMTSIM_PREFIX"
}
