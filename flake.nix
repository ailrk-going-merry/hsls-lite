{
  description = "hsls-lite — lightweight LSP server for microHS";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/48652e9d5aea46e555b3df87354280d4f29cd3a3";
    flake-utils.url  = "github:numtide/flake-utils";
    microhs-src = {
      url   = "github:augustss/MicroHs/v0.17.0.0";
      flake = false;
    };
  };

  outputs = { self, nixpkgs, flake-utils, microhs-src }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};

        mhs = pkgs.stdenv.mkDerivation {
          name    = "mhs-0.17.0.0";
          src     = microhs-src;

          nativeBuildInputs = [ pkgs.gcc ];

          buildPhase = ''
            # Generate mhs.conf from template (no GMP)
            sed -e 's,%GMPFLAGS,,' -e 's,%GMPLIBS,,' mhs.conf.in > mhs.conf

            # Build bootstrap mhs binary from the pre-generated C combinator file
            mkdir -p bin
            cc -w -O3 \
               -Isrc/runtime -Isrc/runtime/unix \
               src/runtime/main.c src/runtime/eval.c \
               generated/mhs.c -lm -o bin/mhs
          '';

          installPhase = ''
            local ver=0.17.0.0
            # mhs looks for config at ../mhs-VER/packages/MicroHs-VER/data/ relative to binary
            local mdata="$out/mhs-$ver/packages/MicroHs-$ver/data"

            install -Dm755 bin/mhs $out/bin/mhs

            # Config and runtime sources (needed when mhs compiles to C)
            mkdir -p $mdata/src/runtime/unix
            cp src/runtime/*.c src/runtime/*.h    $mdata/src/runtime/
            cp src/runtime/unix/*                  $mdata/src/runtime/unix/
            cp mhs.conf                            $mdata/mhs.conf

            # Install the pre-built base package (Prelude + stdlib)
            MHSDIR=$PWD $out/bin/mhs -Q generated/base.pkg $out/mhs-$ver
          '';
        };

        # nixpkgs ships the grammar as a bare 'parser' shared object.
        # Wrap it into a proper lib/ directory with a linker-friendly name.
        tsHaskellLib = pkgs.runCommand "tree-sitter-haskell-lib" {} ''
          mkdir -p $out/lib
          cp ${pkgs.tree-sitter-grammars.tree-sitter-haskell}/parser \
             $out/lib/libtree-sitter-haskell.so
        '';
      in
      {
        packages.mhs = mhs;

        devShells.default = pkgs.mkShell {
          packages = with pkgs; [
            just
            clang
            pkg-config
            tree-sitter
            tsHaskellLib
            mhs
          ];

          shellHook = ''
            export TS_HASKELL_LIB=${tsHaskellLib}/lib
            export LD_LIBRARY_PATH=${tsHaskellLib}/lib:$LD_LIBRARY_PATH
          '';
        };
      }
    );
}
