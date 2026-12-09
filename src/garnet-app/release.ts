/**
 * Pinned downloads for the app KVS (catalog garnet-app): the Garnet server and the
 * .NET runtime it needs. Bumping either means updating version / asset / url / sha256
 * together after re-measuring the asset digest, and choosing a build published more
 * than two weeks earlier (spec/feature/garnet-app.md).
 */
export interface PinnedArchive {
  /** Folder name under `<root>\bin\`, so two versions can sit side by side. */
  id: string;
  version: string;
  asset: string;
  url: string;
  sha256: string;
  /** Zip entries extracted. */
  entries: readonly string[];
  /** Files that must exist after extraction (relative to the install folder). */
  required: readonly string[];
}

/** Garnet 2.2.x, Windows x64 ReadyToRun build. The zip carries only the net10.0 build. */
export const GARNET_RELEASE: PinnedArchive = Object.freeze({
  id: 'garnet-2.2.14',
  version: '2.2.14',
  asset: 'win-x64-based-readytorun.zip',
  url: 'https://github.com/microsoft/garnet/releases/download/v2.2.14/win-x64-based-readytorun.zip',
  sha256: '8d7a99ab34fce4ecdb6c63b54db03407fd442ac083514c752fe98328897e384a',
  entries: Object.freeze(['net10.0']),
  required: Object.freeze(['net10.0/GarnetServer.exe']),
});

/** Relative path of the server inside the Garnet install folder. */
export const GARNET_EXECUTABLE = 'net10.0/GarnetServer.exe';

/**
 * .NET 10 runtime (LTS), Windows x64 binaries zip. GarnetServer.exe is framework
 * dependent; it finds this runtime through DOTNET_ROOT, so nothing is installed
 * machine-wide. The SHA-512 published by Microsoft was checked when pinning.
 */
export const DOTNET_RUNTIME_RELEASE: PinnedArchive = Object.freeze({
  id: 'dotnet-runtime-10.0.15',
  version: '10.0.15',
  asset: 'dotnet-runtime-10.0.15-win-x64.zip',
  url: 'https://builds.dotnet.microsoft.com/dotnet/Runtime/10.0.15/dotnet-runtime-10.0.15-win-x64.zip',
  sha256: 'c9f219ad2ec570478f4b1950ae56f88a48e76cabba75e7f54764a1d8a9009e87',
  entries: Object.freeze(['dotnet.exe', 'host', 'shared', 'LICENSE.txt', 'ThirdPartyNotices.txt']),
  required: Object.freeze(['dotnet.exe', 'host/fxr/10.0.15/hostfxr.dll', 'shared/Microsoft.NETCore.App/10.0.15/coreclr.dll']),
});

/** Marker written after a verified extraction; its presence makes install a no-op. */
export const INSTALL_MARKER = '.garnet-app-install.json';
