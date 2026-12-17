{
  description = "build darktable from source";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    halide = {
      url = "github:halide/Halide/5d95a5ab2fbb8187f44f2dc6d1a1a6b1a417d466";
      flake = false;
    };
    utils.url = "github:numtide/flake-utils";
  };

  outputs =
    {
      self,
      nixpkgs,
      halide,
      utils,
      ...
    }:
    utils.lib.eachDefaultSystem (
      system:
      let
        pkgs = import nixpkgs { inherit system; };
        halideCompiler = pkgs.stdenv.mkDerivation {
          pname = "halide";
          version = "23.0.0-dev";
          src = halide;
          nativeBuildInputs = with pkgs; [ cmake ninja ];
          buildInputs = with pkgs.llvmPackages_23; [ llvm libclang ];
          cmakeFlags = [
            "-DHalide_WASM_BACKEND=OFF"
            "-DHalide_LLVM_SHARED_LIBS=ON"
            "-DWITH_AUTOSCHEDULERS=OFF"
            "-DWITH_PYTHON_BINDINGS=OFF"
            "-DWITH_SERIALIZATION=OFF"
            "-DWITH_TESTS=OFF"
            "-DWITH_TUTORIALS=OFF"
            "-DWITH_UTILS=OFF"
          ];
        };
      in
      {
        packages = rec {
          darktable-git = pkgs.stdenv.mkDerivation rec {
            pname = "darktable";
            version = "git";

            #src = pkgs.lib.cleanSource ../..;
            src = ../..;

            nativeBuildInputs = with pkgs; [
              cmake
              desktop-file-utils
              halideCompiler
              intltool
              ninja
              perl
              pkg-config
              wrapGAppsHook3
              saxon # Use Saxon instead of libxslt to fix XSLT generate-id() consistency issues
              potrace
              gdb
            ];

            buildInputs =
              with pkgs;
              [
                SDL2
                adwaita-icon-theme
                cairo
                curl
                exiv2
                glib
                glib-networking
                gmic
                graphicsmagick
                gtk3
                icu
                isocodes
                jasper
                json-glib
                lcms2
                lensfun
                lerc
                libaom
                libarchive
                #libavif # TODO re-enable once cmake files are fixed (#425306)
                libdatrie
                libepoxy
                libexif
                libgcrypt
                libgpg-error
                libgphoto2
                libheif
                libjpeg
                libjxl
                libpng
                librsvg
                libsecret
                libsysprof-capture
                libthai
                libtiff
                libwebp
                libxml2
                lua5_4
                openexr
                openjpeg
                osm-gps-map
                pcre2
                portmidi
                pugixml
                sqlite
              ]
              ++ pkgs.lib.optionals stdenv.hostPlatform.isLinux [
                alsa-lib
                colord
                colord-gtk
                libselinux
                libsepol
                xorg.libX11
                xorg.libXdmcp
                libxkbcommon
                xorg.libXtst
                util-linux
              ]
              ++ pkgs.lib.optional pkgs.stdenv.hostPlatform.isDarwin gtk-mac-integration
              ++ pkgs.lib.optional pkgs.stdenv.cc.isClang llvmPackages.openmp;

            cmakeFlags = [
              "-DBINARY_PACKAGE_BUILD=ON"
              "-DBUILD_USERMANUAL=False"
            ]
            ++ pkgs.lib.optionals pkgs.stdenv.hostPlatform.isDarwin [
              "-DUSE_COLORD=OFF"
              "-DUSE_KWALLET=OFF"
            ];

            # darktable changed its rpath handling in commit
            # 83c70b876af6484506901e6b381304ae0d073d3c and as a result the
            # binaries can't find libdarktable.so, so change LD_LIBRARY_PATH in
            # the wrappers:
            preFixup =
              let
                libPathEnvVar =
                  if pkgs.stdenv.hostPlatform.isDarwin then "DYLD_LIBRARY_PATH" else "LD_LIBRARY_PATH";
                libPathPrefix =
                  "$out/lib/darktable"
                  + pkgs.lib.optionalString pkgs.stdenv.hostPlatform.isLinux ":${pkgs.vulkan-loader}/lib";
              in
              ''
                gappsWrapperArgs+=(
                  --prefix ${libPathEnvVar} ":" "${libPathPrefix}"
                )
              '';

            postPatch = ''
              patchShebangs ./tools/generate_styles_string.sh
            '';

          }; # END

          default = darktable-git;
        };

        devShells.default = pkgs.mkShell {
          inputsFrom = [ self.packages.${system}.darktable-git ];
        };
      }
    );
}
