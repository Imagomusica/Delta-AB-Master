; Windows installer of SineForma Mastering (Inno Setup 6).
; Installs the VST3 where Pyramix looks for it (C:\Program Files\Common Files\VST3) and the standalone app.
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef BuildDir
  #define BuildDir "..\build\SineFormaMastering_artefacts\Release"
#endif

[Setup]
AppId={{6B1F3C2A-9E4D-4B7A-8C55-5F0D2E7A9C31}
AppName=SineForma Mastering
AppVersion={#AppVersion}
AppPublisher=SineForma Mastering
DefaultDirName={autopf}\SineForma Mastering
DefaultGroupName=SineForma Mastering
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputBaseFilename=SineForma-Mastering-{#AppVersion}-Windows-x64
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=SineForma Mastering

[Languages]
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"

[Types]
Name: "full"; Description: "Installation complète"
Name: "custom"; Description: "Installation personnalisée"; Flags: iscustom

[Components]
Name: "vst3"; Description: "Plugin VST3 (Pyramix, toutes les stations VST3)"; Types: full custom; Flags: fixed
Name: "app"; Description: "Application autonome (traitement de fichiers)"; Types: full

[InstallDelete]
; an older build of the bundle is replaced as a whole
Type: filesandordirs; Name: "{commoncf64}\VST3\SineForma Mastering.vst3"; Components: vst3

[Files]
Source: "{#BuildDir}\VST3\SineForma Mastering.vst3\*"; DestDir: "{commoncf64}\VST3\SineForma Mastering.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BuildDir}\Standalone\SineForma Mastering.exe"; DestDir: "{app}"; Components: app; Flags: ignoreversion

[Icons]
Name: "{group}\SineForma Mastering"; Filename: "{app}\SineForma Mastering.exe"; Components: app

[Messages]
fr.FinishedLabel=SineForma Mastering est installé. Dans Pyramix, relancez le scan des plugins VST3 : le plugin est dans C:\Program Files\Common Files\VST3.
