self:
{
  config,
  lib,
  pkgs,
  ...
}:
let
  inherit (lib)
    mkEnableOption
    mkIf
    mkOption
    types
    ;
  cfg = config.programs.cloudredirect;
  system = pkgs.stdenv.hostPlatform.system;

  cloudLibrary = "${cfg.package}/cloud_redirect.so";

  preloadParts = value: builtins.filter (part: part != "") (lib.splitString ":" value);

  # Preload CloudRedirect once, keeping any other LD_PRELOAD entries.
  withCloudPreload =
    value:
    let
      cloudParts = preloadParts cloudLibrary;
      parts = lib.unique (preloadParts value);
    in
    lib.concatStringsSep ":" (
      [ cloudLibrary ] ++ builtins.filter (part: !builtins.elem part cloudParts) parts
    );

  # Merge CloudRedirect (and this module's extraEnv) into any override of the
  # Steam package, so an existing programs.steam.package override such as one
  # that sets LD_AUDIT for SLSsteam keeps working instead of having its
  # extraEnv replaced.
  mergeSteamArgs =
    args: oldArgs:
    let
      newArgs = if builtins.isFunction args then args oldArgs else args;
      oldEnv = oldArgs.extraEnv or { };
      newEnv = newArgs.extraEnv or { };
      env = oldEnv // cfg.extraEnv // newEnv;
    in
    newArgs
    // {
      extraEnv = env // {
        LD_PRELOAD = withCloudPreload (env.LD_PRELOAD or "");
      };
    };

  injectSteam =
    base:
    base
    // {
      override = args: injectSteam (base.override (mergeSteamArgs args));
    };
in
{
  options.programs.cloudredirect = {
    enable = mkEnableOption "CloudRedirect for the NixOS Steam package";

    package = mkOption {
      type = types.package;
      default = self.packages.${system}.default;
      defaultText = lib.literalExpression "cloudredirect.packages.${system}.default";
      description = "The CloudRedirect package to use.";
    };

    extraEnv = mkOption {
      type = types.attrsOf types.str;
      default = { };
      example = lib.literalExpression ''
        {
          LD_AUDIT = "''${inputs.slssteam.packages.''${pkgs.stdenv.hostPlatform.system}.sls-steam}/SLSsteam.so";
        }
      '';
      description = ''
        Extra environment variables to set for Steam. Use this to keep settings
        from an existing `programs.steam.package` override (for example
        `LD_AUDIT` for SLSsteam) when enabling this module. `LD_PRELOAD` is set
        to CloudRedirect automatically and any `LD_PRELOAD` given here is
        appended after it.
      '';
    };
  };

  config = mkIf cfg.enable {
    environment.systemPackages = [ cfg.package ];

    nixpkgs.overlays = [
      (final: prev: {
        steam = injectSteam prev.steam;
      })
    ];

    # Also set the option directly for configurations that provide
    # `nixpkgs.pkgs` (where overlays from NixOS modules are not applied).
    # mkDefault lets an explicit programs.steam.package win; the overlay above
    # still injects CloudRedirect into that override when overlays are active.
    programs.steam.package = lib.mkDefault (
      pkgs.steam.override {
        extraEnv = cfg.extraEnv // {
          LD_PRELOAD = withCloudPreload (cfg.extraEnv.LD_PRELOAD or "");
        };
      }
    );
  };
}
