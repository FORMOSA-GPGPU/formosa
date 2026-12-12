# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
# SPDX-License-Identifier: Apache-2.0

{ pkgs, simtsim }:

pkgs.mkShell {
  name = "simtsim";
  inputsFrom = [ simtsim ];
  inherit (simtsim) cmakeFlags;
}
