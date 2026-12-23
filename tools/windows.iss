; Inno Setup: the Windows installer, made from dist\ddak-windows-x64
[Setup]
AppId={{6C1E9E0B-7D0C-4B53-9C7C-DDA4DDA4DDA4}
AppName=Ddak
AppVersion={#Version}
AppPublisher=Ddak
AppPublisherURL=https://github.com/onecu-21/ddak
DefaultDirName={autopf}\Ddak
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
ChangesEnvironment=yes
OutputDir=..\dist
OutputBaseFilename=ddak-windows-x64-setup
Compression=lzma2
SolidCompression=yes
LicenseFile=..\LICENSE
UninstallDisplayIcon={app}\bin\ddak.exe

[Files]
Source: "..\dist\ddak-windows-x64\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Registry]
Root: HKA; Subkey: "{code:EnvKey}"; ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}\bin"; Check: NotInPath

[Code]
function EnvKey(Param: String): String;
begin
  if IsAdminInstallMode then Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment' else Result := 'Environment';
end;
function NotInPath: Boolean;
var P: String;
begin
  if not RegQueryStringValue(HKA, EnvKey(''), 'Path', P) then P := '';
  Result := Pos(';' + Uppercase(ExpandConstant('{app}\bin')) + ';', ';' + Uppercase(P) + ';') = 0;
end;
procedure CurUninstallStepChanged(Step: TUninstallStep);
var P, D: String; I: Integer;
begin
  if Step <> usPostUninstall then exit;
  if not RegQueryStringValue(HKA, EnvKey(''), 'Path', P) then exit;
  D := ';' + ExpandConstant('{app}\bin');
  I := Pos(Uppercase(D), Uppercase(P));
  if I > 0 then begin Delete(P, I, Length(D)); RegWriteExpandStringValue(HKA, EnvKey(''), 'Path', P); end;
end;
