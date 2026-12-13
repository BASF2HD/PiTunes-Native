#ifndef Arch
  #define Arch "x64"
#endif
#ifndef SourceDir
  #define SourceDir "PiTunes"
#endif

[Setup]
AppId={{8D6B2A1E-5B7C-4F62-9A2E-9D4E1A2B3C4D}
AppName=PiTunes Native
AppVersion=0.1.0
AppPublisher=BASF2HD
AppPublisherURL=https://github.com/BASF2HD/PiTunes-Native
AppSupportURL=https://github.com/BASF2HD/PiTunes-Native
DefaultDirName={autopf}\PiTunes
DefaultGroupName=PiTunes Native
UninstallDisplayIcon={app}\PiTunes.exe
SetupIconFile=..\..\native\app\pitunes.ico
OutputDir=.
OutputBaseFilename=PiTunes-Setup-{#Arch}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
PrivilegesRequired=admin
#if Arch == "x64"
MinVersion=10.0
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#else
MinVersion=6.1sp1
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\PiTunes Native"; Filename: "{app}\PiTunes.exe"; WorkingDir: "{app}"
Name: "{group}\Uninstall PiTunes Native"; Filename: "{uninstallexe}"
Name: "{autodesktop}\PiTunes Native"; Filename: "{app}\PiTunes.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\PiTunes.exe"; WorkingDir: "{app}"; Description: "{cm:LaunchProgram,PiTunes}"; Flags: nowait postinstall skipifsilent runasoriginaluser unchecked
