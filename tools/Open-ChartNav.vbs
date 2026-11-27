Option Explicit

Dim shell, fso, base, script
Set shell = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
base = fso.GetParentFolderName(WScript.ScriptFullName)
script = base & "\Open-ChartNav.ps1"

If Not fso.FileExists(script) Then
    MsgBox "Open-ChartNav.ps1 not found next to this file.", 48, "ChartNav Web"
    WScript.Quit 1
End If

shell.Run "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File """ & script & """", 0, False