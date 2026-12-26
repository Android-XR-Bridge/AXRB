# For check-setup.mjs: waits for a dialog or an installer window by its title,
# saves a picture of the screen, prints the window's texts and buttons as JSON and
# presses one button. Prints nothing if no such window came; the picture is taken then too.
param([Parameter(Mandatory)][string]$Title, [string]$Button, [int]$Seconds = 60, [string]$Picture)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text;
public static class Dialogs {
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int size);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int size);
  public static IntPtr[] Find(string title) {
    var found = new List<IntPtr>();
    EnumWindows((window, value) => {
      var name = new StringBuilder(200); var text = new StringBuilder(400);
      GetClassName(window, name, 200); GetWindowText(window, text, 400);
      if (IsWindowVisible(window) && name.ToString() == "#32770" && text.ToString().Trim() == title) found.Add(window);
      return true;
    }, IntPtr.Zero);
    return found.ToArray();
  }
}
'@
function Save-Screen {
    if (!$Picture) { return }
    $size = [Windows.Forms.Screen]::PrimaryScreen.Bounds
    $image = New-Object Drawing.Bitmap $size.Width, $size.Height
    [Drawing.Graphics]::FromImage($image).CopyFromScreen(0, 0, 0, 0, $size.Size)
    $image.Save($Picture)
}
$until = (Get-Date).AddSeconds($Seconds)
do {
    foreach ($window in [Dialogs]::Find($Title)) {
        try {
            $all = @([Windows.Automation.AutomationElement]::FromHandle($window).FindAll('Descendants', [Windows.Automation.Condition]::TrueCondition) | Where-Object { !$_.Current.IsOffscreen })
            $buttons = @($all | Where-Object { $_.Current.ControlType.ProgrammaticName -eq 'ControlType.Button' -and $_.Current.IsEnabled })
            $press = $buttons | Where-Object { $Button -and ($_.Current.Name -replace '&', '') -like $Button } | Select-Object -First 1
            if ($Button -and !$press) { continue }
            Save-Screen
            [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
            @{ texts = @($all | Where-Object { $_.Current.ControlType.ProgrammaticName -ne 'ControlType.Button' } | ForEach-Object { $_.Current.Name } | Where-Object { $_ } | Select-Object -Unique)
               buttons = @($buttons | ForEach-Object { $_.Current.Name }) } | ConvertTo-Json -Compress
            if ($press) { $press.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
            exit 0
        } catch [Windows.Automation.ElementNotAvailableException] { }
    }
    Start-Sleep -Milliseconds 300
} while ((Get-Date) -lt $until)
Save-Screen
