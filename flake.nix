{
  description = "hsls-lite — lightweight LSP server for GHC Haskell";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/48652e9d5aea46e555b3df87354280d4f29cd3a3";
    flake-utils.url  = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = nixpkgs.legacyPackages.${system};

        tsHaskellLib = pkgs.runCommand "tree-sitter-haskell-lib" {} ''
          mkdir -p $out/lib
          cp ${pkgs.tree-sitter-grammars.tree-sitter-haskell}/parser \
             $out/lib/libtree-sitter-haskell.so
        '';
      in
      {
        devShells.default = pkgs.mkShell {
          packages = with pkgs; [
            just
            clang
            pkg-config
            tree-sitter
            tsHaskellLib
            ghc
          ];

          shellHook = ''
            export TS_HASKELL_LIB=${tsHaskellLib}/lib
            export LD_LIBRARY_PATH=${tsHaskellLib}/lib:$LD_LIBRARY_PATH
          '';
        };
      }
    );
}
