# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
# SPDX-License-Identifier: Apache-2.0

{ stdenv, fetchFromGitHub, cmake, ninja, formosa-llvm, src }:

let
  # CPU AOT needs only these two of the upstream gitlinks.
  fmt = fetchFromGitHub {
    owner = "fmtlib";
    repo = "fmt";
    rev = "407c905e45ad75fc29bf0f9bb7c5c2fd3475976f";
    hash = "sha256-ZmI1Dv0ZabPlxa02OpERI47jp7zFfjpeWCy1WyuPYZ0=";
  };
  softfloat = fetchFromGitHub {
    owner = "ucb-bar";
    repo = "berkeley-softfloat-3";
    rev = "a0c6494cdc11865811dec815d5c0049fba9d82a8";
    hash = "sha256-TO1DhvUMd2iP5gvY9Hqy9Oas0Da7lD0oRVPBlfAzc90=";
  };
in stdenv.mkDerivation {
  pname = "simtsim";
  version = "0-unstable-${src.shortRev or "local"}";
  inherit src;
  postUnpack = ''
    cp -r ${fmt}/. "$sourceRoot/third-party/fmt/"
    cp -r ${softfloat}/. "$sourceRoot/third-party/softfloat/"
  '';

  nativeBuildInputs = [ cmake ninja ];
  buildInputs = [ formosa-llvm ];
  cmakeFlags = [
    "-DSIMTSIM_REAL_ONLY=ON"
    "-DCMAKE_INSTALL_LIBDIR=lib"
    "-DLLVM_DIR=${formosa-llvm}/lib/cmake/llvm"
    "-DCMAKE_C_COMPILER=${stdenv.cc}/bin/cc"
    "-DCMAKE_CXX_COMPILER=${stdenv.cc}/bin/c++"
  ];
  doCheck = true;
  postInstall = ''
    install -Dm644 ${src}/LICENSE ${src}/NOTICE -t "$out/share/licenses/simtsim"
    install -Dm644 ${fmt}/LICENSE -t "$out/share/licenses/simtsim/fmt"
    install -Dm644 ${softfloat}/COPYING.txt -t "$out/share/licenses/simtsim/softfloat"
  '';
}
