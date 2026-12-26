; Part of the setup (package.json, build.nsis.include). An update goes where AXRB
; is installed, without asking again whether it is for one user or for all.
!macro customInstallMode
  ${if} ${isUpdated}
    ${if} $hasPerMachineInstallation == "1"
    ${andIf} $hasPerUserInstallation == "0"
      StrCpy $isForceMachineInstall "1"
    ${else}
      StrCpy $isForceCurrentInstall "1"
    ${endif}
  ${endif}
!macroend

; electron-builder puts AXRB into a subfolder with its name if the folder's path does
; not contain that name. An update would move AXRB so after a silent installation.
!macro customPageAfterChangeDir
  !undef MUI_PAGE_CUSTOMFUNCTION_PRE
  !define MUI_PAGE_CUSTOMFUNCTION_PRE axrbFolder
  Function axrbFolder
    ${ifNot} ${isUpdated}
      Call instFilesPre
    ${endIf}
  FunctionEnd
!macroend
