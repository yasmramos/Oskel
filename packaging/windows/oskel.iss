; Inno Setup script for the Oskel development engine on Windows.
;
; Build with:
;   iscc /DAppVersion=0.3.0 /DStageDir=C:\path\to\stage packaging\windows\oskel.iss
;
; `StageDir` is the tree produced by `cmake --install --prefix stage`:
;   stage\bin\oskel.exe     the development engine (VM, REPL)
;   stage\bin\oskelc.exe    the host compiler (AOT, no interpreter)
;   stage\bin\oskelld.exe   the project's own linker
;   stage\bin\oskelp.exe    the project and package manager
;   stage\bin\oskel.ico     the language icon (also embedded in every .exe)
;   stage\share\oskel\std\*.oskl
;   stage\lib\oskel\ui\*        (bundled SDL3 and Skia shim)
; The installer reproduces that layout under the install directory, so the
; engine resolves `import std.math` through `..\share\oskel\std` relative to the
; executable, with no environment variable needed.

#ifndef AppVersion
  #define AppVersion "0.3.0"
#endif
#ifndef StageDir
  #define StageDir "..\..\stage"
#endif

#define AppName "Oskel"
#define AppPublisher "Oskel contributors"
#define AppUrl "https://github.com/yasmramos/Oskel"
#define AppExeName "oskel.exe"
; The `.ico` the engine installs beside its binaries: the setup wizard, the
; uninstall entry, the Start-menu shortcut and the `.oskl` association all show
; it, and every shipped `.exe` carries the same image as a resource.
#define AppIcon "{#StageDir}\bin\oskel.ico"

[Setup]
; A fixed AppId ties every version to one product: an upgrade replaces the
; previous install instead of stacking a second entry in "Apps & features".
AppId={{ef996165-7773-4c09-914c-54e4183f16f7}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppUrl}
AppSupportURL={#AppUrl}
AppUpdatesURL={#AppUrl}
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
LicenseFile=..\..\LICENSE
OutputDir=..\..\dist
OutputBaseFilename=oskel-windows-x64-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
; The wizard, the Add/Remove Programs entry and the uninstaller all use the
; language icon rather than Inno's default.
SetupIconFile={#AppIcon}
; The engine and its standard library live under Program Files, and PATH is
; edited in the machine environment, both of which need elevation.
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Broadcast WM_SETTINGCHANGE after install and uninstall, so a PATH edit is
; picked up by newly started processes without a reboot or a logoff.
ChangesEnvironment=yes
UninstallDisplayIcon={app}\bin\oskel.ico
VersionInfoDescription={#AppName} setup
VersionInfoProductName={#AppName}
VersionInfoCompany={#AppPublisher}
VersionInfoCopyright=MIT License

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "addtopath"; Description: "Add Oskel to the system PATH"; GroupDescription: "Integration:"; Flags: checkedonce
Name: "associate"; Description: "Associate .oskl files with Oskel"; GroupDescription: "Integration:"; Flags: unchecked

[Files]
Source: "{#StageDir}\bin\{#AppExeName}"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\bin\oskelc.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\bin\oskelld.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\bin\oskelp.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\bin\bindgen.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\bin\oskelint.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
; The icon is installed as a file as well as embedded in the executables: the
; `.oskl` association points at it, so a `.oskl` file keeps its icon even when
; the shell picks the association's icon instead of the executable's.
Source: "{#StageDir}\bin\oskel.ico"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\share\oskel\std\*"; DestDir: "{app}\share\oskel\std"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\lib\oskel\ui\*"; DestDir: "{app}\lib\oskel\ui"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\bin\{#AppExeName}"; IconFilename: "{app}\bin\oskel.ico"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"; IconFilename: "{app}\bin\oskel.ico"

[Registry]
; `.oskl` file association. `HKA` resolves to `HKLM` in this administrative
; install, so the association is machine-wide and does not land in the
; elevated user's hive (which is what a plain `HKCU` would do here, and what
; Inno warns about). `Software\Classes` is the documented spelling of `HKCR`.
; `uninsdeletevalue`/`uninsdeletekey` remove it on uninstall.
Root: HKA; Subkey: "Software\Classes\.oskl"; ValueType: string; ValueName: ""; ValueData: "Oskel.Source"; Flags: uninsdeletevalue; Tasks: associate
Root: HKA; Subkey: "Software\Classes\Oskel.Source"; ValueType: string; ValueName: ""; ValueData: "Oskel source file"; Flags: uninsdeletekey; Tasks: associate
; The association names the `.ico` rather than `oskel.exe,0`: an association
; icon is cached per file type, so pointing at a file the installer owns lets a
; later icon change land by replacing one file, and it keeps working if the
; executable is rebuilt without the resource.
Root: HKA; Subkey: "Software\Classes\Oskel.Source\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\bin\oskel.ico,0"; Tasks: associate
Root: HKA; Subkey: "Software\Classes\Oskel.Source\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\bin\{#AppExeName}"" ""%1"""; Tasks: associate

[Run]
Filename: "{app}\bin\{#AppExeName}"; Parameters: "--version"; Description: "Check the Oskel installation"; Flags: postinstall nowait skipifsilent

[Code]
const
  EnvironmentKey = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';

{ True when `Path` is not already a whole entry of the machine PATH. The
  comparison wraps both sides in `;` so a partial match (C:\Oskel vs
  C:\Oskel\bin) is not mistaken for a full one, and is case-insensitive
  because Windows paths are. }
function NeedsAddPath(const Path: string): Boolean;
var
  Paths: string;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Paths) then
  begin
    Result := True;
    exit;
  end;
  Result := Pos(';' + Uppercase(Path) + ';', ';' + Uppercase(Paths) + ';') = 0;
end;

procedure EnvAddPath(const Path: string);
var
  Paths: string;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Paths) then
    Paths := '';
  if Paths = '' then
    Paths := Path
  else
    Paths := Paths + ';' + Path;
  if not RegWriteExpandStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Paths) then
    Log('Could not add ' + Path + ' to the machine PATH');
end;

procedure EnvRemovePath(const Path: string);
var
  Paths: string;
  Target: string;
  P: Integer;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Paths) then
    exit;

  Target := ';' + Uppercase(Path) + ';';
  P := Pos(Target, ';' + Uppercase(Paths) + ';');
  if P = 0 then
    exit;

  { P indexes the string with a leading `;` added, so `Path` starts at P in
    that string and at P-1 in `Paths`. A leading entry (P = 1) has no separator
    before it, so the `;` that follows is removed instead. }
  if P = 1 then
    Delete(Paths, 1, Length(Path) + 1)
  else
    Delete(Paths, P - 1, Length(Path) + 1);

  if not RegWriteExpandStringValue(HKEY_LOCAL_MACHINE, EnvironmentKey, 'Path', Paths) then
    Log('Could not remove ' + Path + ' from the machine PATH');
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtopath') then
  begin
    if NeedsAddPath(ExpandConstant('{app}\bin')) then
      EnvAddPath(ExpandConstant('{app}\bin'));
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  { Remove the PATH entry whatever the install-time choice was: a leftover
    entry would point at a directory that no longer exists. }
  if CurUninstallStep = usPostUninstall then
    EnvRemovePath(ExpandConstant('{app}\bin'));
end;
