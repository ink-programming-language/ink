; Ink Toolchain Windows Installer (Inno Setup 6)
; Invoked via:
;   ISCC.exe /DInkVersion=0.0.1 /DInkTriple=x86_64-pc-windows-msvc /DSourceDir=... /DOutputDir=... /DOutputBaseFilename=... packaging\windows\ink_setup.iss

#ifndef InkVersion
  #define InkVersion "0.0.1"
#endif
#ifndef InkTriple
  #define InkTriple "x86_64-pc-windows-msvc"
#endif
#ifndef SourceDir
  #define SourceDir "..\..\build\staged"
#endif
#ifndef OutputDir
  #define OutputDir "..\..\dist"
#endif
#define InkToolchainName InkVersion + "-" + InkTriple
#ifndef OutputBaseFilename
  #define OutputBaseFilename "ink-" + InkToolchainName + "-setup"
#endif

[Setup]
AppId={{8E9B7D21-9A43-4F2C-A9F5-61D4C1E35B70}
AppName=Ink Toolchain
AppVersion={#InkVersion}
AppVerName=Ink Toolchain {#InkVersion} ({#InkTriple})
AppPublisher=Ink Programming Language
AppPublisherURL=https://github.com/ink-programming-language/ink
AppSupportURL=https://github.com/ink-programming-language/ink/issues
AppUpdatesURL=https://github.com/ink-programming-language/ink/releases
DefaultDirName={code:GetDefaultInstallDir}
DisableProgramGroupPage=yes
LicenseFile={#SourceDir}\share\ink\LICENSE
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
Compression=lzma2/fast
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ChangesEnvironment=yes
UninstallDisplayName=Ink Toolchain {#InkVersion} ({#InkTriple})
UninstallDisplayIcon={app}\bin\ink.exe

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "addtopath"; Description: "Add Ink toolchain (bin) to PATH"; GroupDescription: "Environment Variables:"
Name: "setinkhome"; Description: "Set INK_HOME if not already configured"; GroupDescription: "Environment Variables:"; Check: not IsAdminInstallMode
Name: "registerinkup"; Description: "Set as default Ink toolchain in inkup"; GroupDescription: "Toolchain Manager:"; Check: ShouldRegisterWithInkup

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Excludes: "install.cmd,install.ps1,uninstall.ps1"; Flags: ignoreversion recursesubdirs createallsubdirs

[Code]
function GetInkHome(): string;
var
  EnvHome: string;
  UserProf: string;
begin
  EnvHome := Trim(GetEnv('INK_HOME'));
  if EnvHome <> '' then
  begin
    Result := RemoveBackslashUnlessRoot(EnvHome);
    exit;
  end;
  UserProf := Trim(GetEnv('USERPROFILE'));
  if UserProf <> '' then
  begin
    Result := RemoveBackslashUnlessRoot(UserProf) + '\.ink';
    exit;
  end;
  Result := ExpandConstant('{localappdata}\ink');
end;

function GetDefaultInstallDir(Param: string): string;
begin
  if IsAdminInstallMode then
    Result := ExpandConstant('{autopf}\Ink\toolchains\{#InkToolchainName}')
  else
    Result := GetInkHome() + '\toolchains\{#InkToolchainName}';
end;

function GetExpectedInkupDir(): string;
begin
  if IsAdminInstallMode then
    Result := ExpandConstant('{autopf}\Ink\toolchains\{#InkToolchainName}')
  else
    Result := GetInkHome() + '\toolchains\{#InkToolchainName}';
end;

function ShouldRegisterWithInkup(): Boolean;
begin
  Result := not IsAdminInstallMode;
end;

function GetEnvRootKey(): Integer;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function GetEnvSubKey(): string;
begin
  if IsAdminInstallMode then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

function NormalizeDirForCompare(const S: string): string;
var
  T: string;
begin
  T := Trim(S);
  if (Length(T) >= 2) and (T[1] = '"') and (T[Length(T)] = '"') then
    T := Copy(T, 2, Length(T) - 2);
  Result := Uppercase(RemoveBackslashUnlessRoot(T));
end;

procedure EnvAddPath(const DirToAdd: string);
var
  RootKey: Integer;
  SubKey: string;
  OrigPath: string;
  Remaining: string;
  Entry: string;
  TargetNorm: string;
  SemiPos: Integer;
begin
  RootKey := GetEnvRootKey();
  SubKey := GetEnvSubKey();
  OrigPath := '';
  RegQueryStringValue(RootKey, SubKey, 'Path', OrigPath);

  TargetNorm := NormalizeDirForCompare(DirToAdd);
  Remaining := OrigPath;
  while Remaining <> '' do
  begin
    SemiPos := Pos(';', Remaining);
    if SemiPos > 0 then
    begin
      Entry := Copy(Remaining, 1, SemiPos - 1);
      Delete(Remaining, 1, SemiPos);
    end
    else
    begin
      Entry := Remaining;
      Remaining := '';
    end;
    if (Entry <> '') and (NormalizeDirForCompare(Entry) = TargetNorm) then
      exit;
  end;

  if (OrigPath <> '') and (OrigPath[Length(OrigPath)] <> ';') then
    OrigPath := OrigPath + ';';
  OrigPath := OrigPath + DirToAdd;
  RegWriteExpandStringValue(RootKey, SubKey, 'Path', OrigPath);
end;

procedure EnvRemovePath(const DirToRemove: string);
var
  RootKey: Integer;
  SubKey: string;
  OrigPath: string;
  NewPath: string;
  Remaining: string;
  Entry: string;
  TargetNorm: string;
  SemiPos: Integer;
  Changed: Boolean;
begin
  RootKey := GetEnvRootKey();
  SubKey := GetEnvSubKey();
  if not RegQueryStringValue(RootKey, SubKey, 'Path', OrigPath) then
    exit;

  TargetNorm := NormalizeDirForCompare(DirToRemove);
  Remaining := OrigPath;
  NewPath := '';
  Changed := False;

  while Remaining <> '' do
  begin
    SemiPos := Pos(';', Remaining);
    if SemiPos > 0 then
    begin
      Entry := Copy(Remaining, 1, SemiPos - 1);
      Delete(Remaining, 1, SemiPos);
    end
    else
    begin
      Entry := Remaining;
      Remaining := '';
    end;
    if Entry = '' then
      continue;
    if NormalizeDirForCompare(Entry) = TargetNorm then
    begin
      Changed := True;
      continue;
    end;
    if NewPath <> '' then
      NewPath := NewPath + ';';
    NewPath := NewPath + Entry;
  end;

  if Changed then
    RegWriteExpandStringValue(RootKey, SubKey, 'Path', NewPath);
end;

procedure SetInkHomeIfEmpty();
var
  Existing: string;
begin
  if IsAdminInstallMode then
    exit;
  Existing := '';
  if (not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'INK_HOME', Existing)) or (Trim(Existing) = '') then
    RegWriteStringValue(HKEY_CURRENT_USER, 'Environment', 'INK_HOME', GetInkHome());
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  BinDir: string;
  InkupExe: string;
  InkHomeDir: string;
  ResultCode: Integer;
begin
  if CurStep = ssPostInstall then
  begin
    BinDir := ExpandConstant('{app}\bin');
    if WizardIsTaskSelected('addtopath') then
      EnvAddPath(BinDir);

    if (not IsAdminInstallMode) and WizardIsTaskSelected('setinkhome') then
      SetInkHomeIfEmpty();

    if (not IsAdminInstallMode) and WizardIsTaskSelected('registerinkup') then
    begin
      if NormalizeDirForCompare(ExpandConstant('{app}')) = NormalizeDirForCompare(GetExpectedInkupDir()) then
      begin
        InkupExe := ExpandConstant('{app}\bin\inkup.exe');
        InkHomeDir := GetInkHome();
        if FileExists(InkupExe) then
          Exec(InkupExe, '--ink-home "' + InkHomeDir + '" default "{#InkToolchainName}"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
      end;
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
  begin
    EnvRemovePath(ExpandConstant('{app}\bin'));
  end;
end;
