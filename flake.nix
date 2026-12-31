{
  description = "CloudRedirect - back up Steam saves for non-owned AppIDs to your own cloud";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    {
      self,
      nixpkgs,
    }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems =
        fn:
        nixpkgs.lib.genAttrs systems (
          system:
          let
            pkgs = import nixpkgs { inherit system; };
          in
          fn pkgs
        );
      mkPackage =
        pkgs:
        pkgs.callPackage ./nix/package.nix {
          rev = self.shortRev or self.dirtyShortRev or "unknown";
        };
    in
    {
      formatter = forAllSystems (pkgs: pkgs.nixfmt-tree);

      packages = forAllSystems (pkgs: rec {
        cloudredirect = mkPackage pkgs;
        default = cloudredirect;
      });

      nixosModules = rec {
        cloudredirect = import ./nix/module.nix self;
        default = cloudredirect;
      };

      # Also expose the package as an overlay so it can be installed
      # declaratively with `environment.systemPackages` or `home.packages`.
      overlays.default = final: prev: {
        cloudredirect = self.packages.${final.stdenv.hostPlatform.system}.default;
      };
    };
}
