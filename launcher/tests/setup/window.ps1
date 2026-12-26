# For check-setup.mjs: waits for a dialog or an installer window by its title,
# saves a picture of the screen, prints the window's texts and buttons as JSON and
# presses one button. Prints nothing if no such window came; the picture is taken then too.
param([Parameter(Mandatory)][string]$Title, [string]$Button, [int]$Seconds = 60, [string]$Picture)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName Accessibility, System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies Accessibility @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text; using Accessibility;
public static class Dialogs {
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, Each each, IntPtr value);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr window);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr window, int message, IntPtr wide, IntPtr value);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int size);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr window, int message, IntPtr size, StringBuilder text, int flags, int wait, out IntPtr result);
  [DllImport("oleacc.dll")] static extern int AccessibleObjectFromWindow(IntPtr window, int id, ref Guid type, [MarshalAs(UnmanagedType.IUnknown)] out object found);
  [DllImport("oleacc.dll")] static extern int AccessibleChildren(IAccessible parent, int start, int count, [Out] object[] children, out int found);
  static string Class(IntPtr window) { var text = new StringBuilder(200); GetClassName(window, text, 200); return text.ToString(); }
  static string Text(IntPtr window) { var text = new StringBuilder(2000); IntPtr result; SendMessageTimeout(window, 0x0D, (IntPtr)2000, text, 2, 2000, out result); return text.ToString().Trim(); }
  static List<IntPtr> Children(IntPtr parent) {
    var found = new List<IntPtr>();
    EnumChildWindows(parent, (window, value) => { if (IsWindowVisible(window)) found.Add(window); return true; }, IntPtr.Zero);
    return found;
  }
  public static IntPtr[] Find(string title) {
    var found = new List<IntPtr>();
    EnumWindows((window, value) => { if (IsWindowVisible(window) && Class(window) == "#32770" && Text(window) == title) found.Add(window); return true; }, IntPtr.Zero);
    return found.ToArray();
  }
  public static Dictionary<string, IntPtr> Buttons(IntPtr window) {
    var found = new Dictionary<string, IntPtr>();
    foreach (var child in Children(window)) if (Class(child) == "Button" && IsWindowEnabled(child) && Text(child) != "") found[Text(child).Replace("&", "")] = child;
    return found;
  }
  // Windows' own dialogs draw their texts themselves and name them for screen readers.
  static void Names(IAccessible item, List<string> found, int depth) {
    if (depth > 12) return;
    int count = 0; try { count = item.accChildCount; } catch { }
    if (count < 1) return;
    var children = new object[count]; int number;
    AccessibleChildren(item, 0, count, children, out number);
    foreach (var child in children) {
      try {
        var inner = child as IAccessible;
        var name = inner != null ? inner.get_accName(0) : child is int ? item.get_accName(child) : null;
        if (!string.IsNullOrWhiteSpace(name) && !found.Contains(name.Trim())) found.Add(name.Trim());
        if (inner != null) Names(inner, found, depth + 1);
      } catch { }
    }
  }
  public static string[] Texts(IntPtr window) {
    var found = new List<string>();
    foreach (var child in Children(window)) if (Class(child) != "Button" && Text(child) != "") found.Add(Text(child));
    var type = new Guid("618736E0-3C3D-11CF-810C-00AA00389B71"); object item;
    if (AccessibleObjectFromWindow(window, -4, ref type, out item) == 0 && item is IAccessible) Names((IAccessible)item, found, 0);
    return found.ToArray();
  }
  public static void Press(IntPtr button) { PostMessage(button, 0xF5, IntPtr.Zero, IntPtr.Zero); }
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
        $buttons = [Dialogs]::Buttons($window)
        if ($Button -and !$buttons.ContainsKey($Button)) { continue }
        Save-Screen
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        @{ texts = @([Dialogs]::Texts($window)); buttons = @($buttons.Keys) } | ConvertTo-Json -Compress
        if ($Button) { [Dialogs]::Press($buttons[$Button]) }
        exit 0
    }
    Start-Sleep -Milliseconds 300
} while ((Get-Date) -lt $until)
Save-Screen
