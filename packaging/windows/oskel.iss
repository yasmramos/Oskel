; Inno Setup script for the Oskel development engine on Windows.
;
; Build with:
;   iscc /DAppVersion=0.8.0 /DStageDir=C:\path\to\stage packaging\windows\oskel.iss
;
; `StageDir` is the tree produced by `cmake --install --prefix stage`:
;   stage\bin\oskel.exe     the development engine (VM, REPL)
;   stage\bin\oskelc.exe    the host compiler (AOT, no interpreter)
;   stage\bin\oskelld.exe   the project's own linker
;   stage\bin\oskelv.exe    the image verifier
;   stage\bin\oskelp.exe    the project and package manager
;   stage\bin\oskeldoc.exe  the documentation generator
;   stage\bin\oskel-fmt.exe the formatter
;   stage\bin\oskel-lsp.exe the language server
;   stage\bin\oskel-frontend.dll  its private ABI library
;   stage\bin\oskel.ico     the language icon (also embedded in every .exe)
;   stage\share\oskel\std\*.oskl
;   stage\share\oskelp\src\oskelp\*.oskl   (the Oskel oskelp implementation)
;   stage\share\oskeldoc\src\oskeldoc\*.oskl (the Oskel oskeldoc implementation)
;   stage\share\bindgen\src\bindgen\*.oskl (the Oskel bindgen implementation)
;   stage\lib\oskel\ui\*        (bundled SDL3 and Skia shim)
; The installer reproduces that layout under the install directory, so the
; engine resolves `import std.math` through `..\share\oskel\std` relative to the
; executable, with no environment variable needed.

; The release workflow always passes /DAppVersion; this fallback only keeps a
; local build from inheriting an old release number.
#ifndef AppVersion
  #define AppVersion "0.8.0"
#endif
; VersionInfoProductVersion only accepts numbers separated by dots. A release
; tag such as `v0.6.0-rc1` still gets a valid binary product version.
#if Pos("-", AppVersion) > 0
  #define AppVersionBase Copy(AppVersion, 1, Pos("-", AppVersion) - 1)
#else
  #define AppVersionBase Copy(AppVersion, 1, Len(AppVersion))
#endif
#if Pos("+", AppVersionBase) > 0
  #define AppVersionNumeric Copy(AppVersionBase, 1, Pos("+", AppVersionBase) - 1)
#else
  #define AppVersionNumeric Copy(AppVersionBase, 1, Len(AppVersionBase))
#endif
#ifndef StageDir
  #define StageDir "..\..\stage"
#endif

#define AppName "Oskel"
#define AppPublisher "Oskel contributors"
#define AppUrl "https://github.com/yasmramos/Oskel"
#define AppExeName "oskel.exe"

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
; language icon the engine installs beside its binaries rather than Inno's
; default. The path is spelled out here rather than through a `#define`,
; because ISPP expands an inline `{#...}` in a section line and a definition
; that carries one is not expanded a second time at use.
SetupIconFile={#StageDir}\bin\oskel.ico
; The default is a machine-wide install under Program Files. The install-mode
; dialog also allows a per-user install for accounts that cannot elevate;
; `{autopf}`, `HKA` and the PATH code below all follow the chosen mode.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Broadcast WM_SETTINGCHANGE after install and uninstall, so a PATH edit is
; picked up by newly started processes without a reboot or a logoff.
ChangesEnvironment=yes
; Notify the shell after the `.oskl` association changes; without this the
; association can stay stale until the next logon.
ChangesAssociations=yes
UninstallDisplayIcon={app}\bin\oskel.ico
VersionInfoVersion={#AppVersionNumeric}
VersionInfoDescription={#AppName} setup
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersionNumeric}
VersionInfoProductTextVersion={#AppVersion}
VersionInfoTextVersion={#AppVersion}
VersionInfoCompany={#AppPublisher}
VersionInfoCopyright=MIT License

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "addtopath"; Description: "Add Oskel to the PATH"; GroupDescription: "Integration:"; Flags: checkedonce
Name: "associate"; Description: "Associate .oskl files with Oskel"; GroupDescription: "Integration:"; Flags: unchecked
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
; The stage bin directory contains only the shipped tools and the icon, so a
; wildcard keeps a future `oskel*` tool from being left out of the installer.
Source: "{#StageDir}\bin\*.exe"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace
Source: "{#StageDir}\bin\*.dll"; DestDir: "{app}\bin"; Flags: ignoreversion restartreplace skipifsourcedoesntexist
; The icon is installed as a file as well as embedded in the executables: the
; `.oskl` association points at it, so a `.oskl` file keeps its icon even when
; the shell picks the association's icon instead of the executable's.
Source: "{#StageDir}\bin\oskel.ico"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "{#StageDir}\share\oskel\std\*"; DestDir: "{app}\share\oskel\std"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\share\oskelp\src\*"; DestDir: "{app}\share\oskelp\src"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\share\oskeldoc\src\*"; DestDir: "{app}\share\oskeldoc\src"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\share\bindgen\src\*"; DestDir: "{app}\share\bindgen\src"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\lib\oskel\ui\*"; DestDir: "{app}\lib\oskel\ui"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "{#StageDir}\lib\oskel\tls\*"; DestDir: "{app}\lib\oskel\tls"; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "..\..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\{#AppName}"; Filename: "{app}\bin\{#AppExeName}"; IconFilename: "{app}\bin\oskel.ico"
Name: "{group}\Uninstall {#AppName}"; Filename: "{uninstallexe}"; IconFilename: "{app}\bin\oskel.ico"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\bin\{#AppExeName}"; IconFilename: "{app}\bin\oskel.ico"; Tasks: desktopicon

[Registry]
; `.oskl` file association. `HKA` follows the install mode: `HKLM` for the
; machine-wide install and `HKCU` for the per-user one, so the association
; never lands in the elevated user's hive by accident. `Software\Classes` is
; the documented spelling of `HKCR`. `uninsdeletevalue`/`uninsdeletekey` remove
; it on uninstall.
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
  EnvironmentKeyMachine = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';
  EnvironmentKeyUser = 'Environment';
  AppRegistryKey = 'Software\Oskel';

var
  PreviousInstall: Boolean;

function PathRoot: Integer;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function EnvironmentKeyFor(Root: Integer): String;
begin
  if Root = HKEY_LOCAL_MACHINE then
    Result := EnvironmentKeyMachine
  else
    Result := EnvironmentKeyUser;
end;

{ Strips the optional quotes Windows allows around a PATH entry. }
function NormalizePathEntry(const Entry: String): String;
begin
  Result := Trim(Entry);
  if Length(Result) >= 2 then
  begin
    if (Result[1] = '"') and (Result[Length(Result)] = '"') then
      Result := Copy(Result, 2, Length(Result) - 2);
  end;
end;

function SamePathEntry(const A, B: String): Boolean;
begin
  Result := Uppercase(NormalizePathEntry(A)) = Uppercase(NormalizePathEntry(B));
end;

{ True when `Path` is not already a whole entry of the PATH value under
  `Root`. Empty entries are ignored, and a quoted entry is compared without
  its quotes. }
function NeedsAddPath(Root: Integer; const Path: String): Boolean;
var
  Paths, Entry: String;
  P: Integer;
begin
  Result := True;
  if not RegQueryStringValue(Root, EnvironmentKeyFor(Root), 'Path', Paths) then
    exit;

  while Paths <> '' do
  begin
    P := Pos(';', Paths);
    if P = 0 then
    begin
      Entry := Paths;
      Paths := '';
    end
    else
    begin
      Entry := Copy(Paths, 1, P - 1);
      Paths := Copy(Paths, P + 1, Length(Paths) - P);
    end;
    if (Entry <> '') and SamePathEntry(Entry, Path) then
    begin
      Result := False;
      exit;
    end;
  end;
end;

function EnvAddPath(Root: Integer; const Path: String): Boolean;
var
  Paths: String;
begin
  if not RegQueryStringValue(Root, EnvironmentKeyFor(Root), 'Path', Paths) then
    Paths := '';
  if Paths = '' then
    Paths := Path
  else if Paths[Length(Paths)] = ';' then
    Paths := Paths + Path
  else
    Paths := Paths + ';' + Path;
  Result := RegWriteExpandStringValue(Root, EnvironmentKeyFor(Root), 'Path', Paths);
  if not Result then
    Log('Could not add ' + Path + ' to the PATH');
end;

{ Rebuilds PATH without every occurrence of `Path`. Deleting a fixed slice
  at Pos(';' + Path + ';') removes the preceding entry when the target is in
  the middle and corrupts the value for a trailing entry. }
procedure EnvRemovePath(Root: Integer; const Path: String);
var
  Paths, Remaining, Entry: String;
  P: Integer;
  Removed: Boolean;
begin
  if not RegQueryStringValue(Root, EnvironmentKeyFor(Root), 'Path', Paths) then
    exit;

  Remaining := '';
  Removed := False;
  while Paths <> '' do
  begin
    P := Pos(';', Paths);
    if P = 0 then
    begin
      Entry := Paths;
      Paths := '';
    end
    else
    begin
      Entry := Copy(Paths, 1, P - 1);
      Paths := Copy(Paths, P + 1, Length(Paths) - P);
    end;
    if (Entry <> '') and SamePathEntry(Entry, Path) then
      Removed := True
    else if Entry <> '' then
    begin
      if Remaining <> '' then
        Remaining := Remaining + ';';
      Remaining := Remaining + Entry;
    end;
  end;

  if Removed then
  begin
    if not RegWriteExpandStringValue(Root, EnvironmentKeyFor(Root), 'Path', Remaining) then
      Log('Could not remove ' + Path + ' from the PATH');
  end;
end;

{ Finds the hive where a previous install recorded that it added the PATH
  entry. The uninstaller may run in a different install mode than the original
  setup, so both hives are checked. }
function StoredPathRoot: Integer;
var
  Added: Cardinal;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;

  if RegQueryDWordValue(Result, AppRegistryKey, 'PathAdded', Added) then
  begin
    if Added <> 0 then
      exit;
  end;

  if Result = HKEY_LOCAL_MACHINE then
    Result := HKEY_CURRENT_USER
  else
    Result := HKEY_LOCAL_MACHINE;

  if RegQueryDWordValue(Result, AppRegistryKey, 'PathAdded', Added) then
  begin
    if Added <> 0 then
      exit;
  end;

  Result := 0;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Root: Integer;
  BinDir: String;
begin
  if CurStep = ssInstall then
    PreviousInstall := FileExists(ExpandConstant('{app}\bin\{#AppExeName}'));

  if CurStep = ssPostInstall then
  begin
    if not WizardIsTaskSelected('addtopath') then
      exit;

    Root := PathRoot;
    BinDir := ExpandConstant('{app}\bin');
    if NeedsAddPath(Root, BinDir) then
    begin
      if EnvAddPath(Root, BinDir) then
      begin
        if not RegWriteDWordValue(Root, AppRegistryKey, 'PathAdded', 1) then
          Log('Could not record the PATH change');
      end;
    end
    else if PreviousInstall then
    begin
      { An older installer wrote the entry without a marker. Mark it so this
        uninstaller removes it, matching the old behavior. }
      if not RegWriteDWordValue(Root, AppRegistryKey, 'PathAdded', 1) then
        Log('Could not record the PATH change');
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Root: Integer;
begin
  if CurUninstallStep <> usPostUninstall then
    exit;

  Root := StoredPathRoot;
  if Root = 0 then
    exit;

  EnvRemovePath(Root, ExpandConstant('{app}\bin'));
  if not RegDeleteValue(Root, AppRegistryKey, 'PathAdded') then
    Log('Could not remove the PATH marker');
  RegDeleteKeyIfEmpty(Root, AppRegistryKey);
end;
