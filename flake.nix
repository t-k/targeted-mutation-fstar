{
  description = "targeted-mutation-fstar: Verified F* and Pulse targeted mutation testing";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
  };

  outputs = { self, nixpkgs }:
    let
      systems = [ "aarch64-darwin" "x86_64-darwin" "x86_64-linux" "aarch64-linux" ];
      forAllSystems = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
    in
    {
      packages = forAllSystems (pkgs: rec {
        targeted-mutation-fstar = pkgs.stdenv.mkDerivation {
          pname = "targeted-mutation-fstar";
          version = "0.12.0";
          src = self;

          buildPhase = ''
            make build
          '';

          installPhase = ''
            make install PREFIX=$out
          '';

          meta = with pkgs.lib; {
            description = "Targeted mutation testing for F* and Pulse with a verified F*/Pulse core";
            homepage = "https://github.com/t-k/targeted-mutation-fstar";
            license = licenses.asl20;
            platforms = platforms.unix;
            mainProgram = "targeted-mutation-fstar";
          };
        };
        default = targeted-mutation-fstar;
      });

      apps = forAllSystems (pkgs: {
        default = {
          type = "app";
          program = "${self.packages.${pkgs.system}.targeted-mutation-fstar}/bin/targeted-mutation-fstar";
        };
      });
    };
}
