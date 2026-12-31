{
  lib,
  stdenv,
  cmake,
  ninja,
  curl,
  rev ? "unknown",
}:
let
  versionProps = builtins.readFile ../Version.props;
  versionLine = lib.findFirst (line: lib.hasInfix "<ReleaseVersion>" line) "" (
    lib.splitString "\n" versionProps
  );
  releaseVersion = builtins.head (
    builtins.match ".*<ReleaseVersion>([^<]+)</ReleaseVersion>.*" versionLine
  );
  prereleaseLine = lib.findFirst (line: lib.hasInfix "<ReleasePrerelease>" line) "" (
    lib.splitString "\n" versionProps
  );
  prereleaseMatch = builtins.match ".*<ReleasePrerelease>([^<]*)</ReleasePrerelease>.*" prereleaseLine;
  prerelease = if prereleaseMatch == null then "" else builtins.head prereleaseMatch;
  sources = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../Version.props
      ../CMakeLists.txt
      ../cmake
      ../src
      ../tests
      ../scripts
    ];
  };
in
stdenv.mkDerivation {
  pname = "cloudredirect";
  version = releaseVersion + prerelease;

  src = sources;

  nativeBuildInputs = [
    cmake
    ninja
  ];

  buildInputs = [
    curl
  ];

  cmakeFlags = [
    # NixOS Steam runs in an FHS environment built from this nixpkgs, so the
    # host toolchain is the compatible one here (unlike release Steam Runtime
    # builds, which use the glibc 2.31 sysroot in scripts/build-linux64.sh).
    "-DCR_HOST_BUILD=ON"
    "-DCR_GIT_SHA=${rev}"
    "-DCURL_LIBRARY=${lib.getLib curl}/lib/libcurl.so"
    "-DCURL_INCLUDE_DIR=${lib.getDev curl}/include"
  ];

  # The CMake project defines Windows/UI/test targets as well. Only the
  # Steam-injected library and matching CLI are shipped in this package.
  buildPhase = ''
    runHook preBuild
    cmake --build . --target cloud_redirect cloud_redirect_cli --parallel "$NIX_BUILD_CORES"
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall

    install -Dm755 cloud_redirect.so "$out/cloud_redirect.so"
    install -Dm755 cloud_redirect_cli "$out/cloud_redirect_cli"

    # Convenience paths for consumers that look in the usual Unix locations.
    # The CLI locates its library next to its real executable, so keep the
    # binary at the top level and make the bin/ entry a symlink to it.
    mkdir -p "$out/lib" "$out/bin"
    ln -s ../cloud_redirect.so "$out/lib/cloud_redirect.so"
    ln -s ../cloud_redirect_cli "$out/bin/cloud_redirect_cli"

    runHook postInstall
  '';

  # Make sure the injected library can find libcurl even outside the Steam
  # FHS environment (for example when using the CLI or testing locally).
  postFixup = ''
    patchelf --set-rpath "${lib.makeLibraryPath [ curl ]}" "$out/cloud_redirect.so"
  '';

  passthru = {
    library = "${placeholder "out"}/cloud_redirect.so";
    cli = "${placeholder "out"}/bin/cloud_redirect_cli";
  };

  meta = {
    description = "Steam Cloud save syncing for non-owned AppIDs";
    homepage = "https://github.com/Exadous/cloudredirect";
    license = lib.licenses.mit;
    platforms = [
      "x86_64-linux"
      "aarch64-linux"
    ];
    mainProgram = "cloud_redirect_cli";
  };
}
