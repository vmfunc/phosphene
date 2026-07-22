{ lib, stdenv, kernel }:

stdenv.mkDerivation {
  pname = "phosphene";
  version = "0.1.0";

  src = lib.cleanSource ../.;

  hardeningDisable = [ "pic" "format" ];
  nativeBuildInputs = kernel.moduleBuildDependencies;

  makeFlags = [
    "KDIR=${kernel.dev}/lib/modules/${kernel.modDirVersion}/build"
  ];

  installPhase = ''
    runHook preInstall
    install -Dm644 phosphene.ko \
      $out/lib/modules/${kernel.modDirVersion}/extra/phosphene.ko
    runHook postInstall
  '';

  meta = {
    description = "CRT post-processing for the Linux framebuffer console";
    homepage = "https://github.com/vmfunc/phosphene";
    license = lib.licenses.gpl2Only;
    platforms = [ "x86_64-linux" "aarch64-linux" ];
  };
}
