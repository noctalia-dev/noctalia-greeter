{
  lib,
  stdenv,
  fetchurl,
  meson,
  ninja,
  pkg-config,
  wayland-scanner,
  wayland,
  wayland-protocols,
  wlroots_0_20,
  libGL,
  libglvnd,
  freetype,
  fontconfig,
  cairo,
  pango,
  harfbuzz,
  libxkbcommon,
  libwebp,
  libjxl,
  glib,
  librsvg,
  libxml2,
  nlohmann_json,
  tomlplusplus,
  stb,
  jemalloc,
  tzdata,
}: let
  version = lib.fileContents ../VERSION;
  # nixpkgs' stb snapshot predates stb_image_resize2.h. Keep using the system
  # package, but update its source to the revision the project previously
  # vendored until nixpkgs updates it.
  stbWithResize2 = stb.overrideAttrs {
    version = "0-unstable-2026-03-13";
    src = fetchurl {
      url = "https://github.com/nothings/stb/archive/904aa67e1e2d1dec92959df63e700b166d5c1022.tar.gz";
      hash = "sha256-h32Bx1qTYIJeLm2Ut5PXqa/+l+Lb7pfIP8hWY8JfDCc=";
    };
  };
in
  stdenv.mkDerivation {
    pname = "noctalia-greeter";
    inherit version;

    src = lib.cleanSourceWith {
      src = ./..;
      filter =
        path: type:
        lib.cleanSourceFilter path type
        && !(type == "directory" && builtins.elem (baseNameOf path) [
          "build"
          "build-asan"
          "build-release"
        ]);
    };

    nativeBuildInputs = [
        meson
        ninja
        pkg-config
        wayland-scanner
        jemalloc
    ];

    buildInputs = [
      wayland
      wayland-protocols
      wlroots_0_20
      libGL
      libglvnd
      freetype
      fontconfig
      cairo
      pango
      harfbuzz
      libxkbcommon
      libwebp
      libjxl
      glib
      librsvg
      libxml2
      nlohmann_json
      tomlplusplus
      stbWithResize2
    ];


    mesonBuildType = "release";
    # The NixOS module owns account/state declarations, including custom groups.
    mesonFlags = [
      "-Dlegacy_tmpfiles=false"
      "-Dtimezone_data_dir=${tzdata}/share/zoneinfo"
    ];

    ninjaFlags = ["-v"];

    # Exercise the shared timezone code with a clean environment: privileged
    # helper calls must not depend on a caller supplying TZDIR.
    doCheck = true;
    checkPhase = ''
      runHook preCheck
      meson compile -C . -j "$NIX_BUILD_CORES" time-format-test time-locale-test widget-clock-settings-test
      env -i PATH="$PATH" HOME="$TMPDIR" LANG=C LC_ALL=C TZDIR=/noctalia-test-missing-zoneinfo \
        meson test -C . --no-rebuild --print-errorlogs time-format time-locale widget-clock-settings
      runHook postCheck
    '';

    meta = with lib; {
      description = "Noctalia Greeter - A minimal login greeter for greetd that matches the look and feel of Noctalia Shell";
      homepage = "https://github.com/noctalia-dev/noctalia-greeter";
      license = licenses.mit;
      platforms = platforms.linux;
      mainProgram = "noctalia-greeter";
    };
  }
