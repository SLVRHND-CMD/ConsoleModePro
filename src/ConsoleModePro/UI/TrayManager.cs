using System.Runtime.InteropServices;
using ConsoleModePro.Services;
using Drawing = System.Drawing;
using Forms = System.Windows.Forms;

namespace ConsoleModePro.UI;

public sealed class TrayManager : IDisposable
{
    private readonly Forms.NotifyIcon _notifyIcon;
    private readonly Forms.ToolStripMenuItem _openMenuItem;
    private readonly Forms.ToolStripMenuItem _deactivateMenuItem;
    private readonly Forms.ToolStripMenuItem _openLogsMenuItem;
    private readonly Forms.ToolStripMenuItem _exitMenuItem;
    private readonly Drawing.Icon _idleIcon;
    private readonly nint _idleHIcon;
    private readonly Drawing.Icon _activeIcon;
    private readonly nint _activeHIcon;
    private readonly Drawing.Icon _warningIcon;
    private readonly nint _warningHIcon;
    private bool _disposed;

    public TrayManager(
        Action onOpenRequested,
        Action onDeactivateRequested,
        Action onOpenLogsRequested,
        Action onExitRequested)
    {
        (_idleIcon, _idleHIcon) = CreateProgrammaticIcon(Drawing.Color.FromArgb(59, 130, 246));
        (_activeIcon, _activeHIcon) = CreateProgrammaticIcon(Drawing.Color.FromArgb(16, 185, 129));
        (_warningIcon, _warningHIcon) = CreateProgrammaticIcon(Drawing.Color.FromArgb(245, 158, 11));

        _openMenuItem = new Forms.ToolStripMenuItem("Open ConsoleMode Pro");
        _openMenuItem.Click += (_, _) => onOpenRequested();

        _deactivateMenuItem = new Forms.ToolStripMenuItem("Deactivate Session")
        {
            Enabled = false
        };
        _deactivateMenuItem.Click += (_, _) => onDeactivateRequested();

        _openLogsMenuItem = new Forms.ToolStripMenuItem("Open Logs Folder");
        _openLogsMenuItem.Click += (_, _) => onOpenLogsRequested();

        _exitMenuItem = new Forms.ToolStripMenuItem("Exit");
        _exitMenuItem.Click += (_, _) => onExitRequested();

        var contextMenu = new Forms.ContextMenuStrip();
        contextMenu.Items.Add(_openMenuItem);
        contextMenu.Items.Add(_deactivateMenuItem);
        contextMenu.Items.Add(_openLogsMenuItem);
        contextMenu.Items.Add(new Forms.ToolStripSeparator());
        contextMenu.Items.Add(_exitMenuItem);

        _notifyIcon = new Forms.NotifyIcon
        {
            Icon = _idleIcon,
            Text = "ConsoleMode Pro - Ready",
            ContextMenuStrip = contextMenu,
            Visible = true
        };
        _notifyIcon.DoubleClick += (_, _) => onOpenRequested();
    }

    public void UpdateStatus(SessionState state, string statusText)
    {
        if (_disposed)
        {
            return;
        }

        _deactivateMenuItem.Enabled = state != SessionState.Idle;

        bool isWarning = statusText.Contains("Warning", StringComparison.OrdinalIgnoreCase) ||
                         statusText.Contains("not running", StringComparison.OrdinalIgnoreCase) ||
                         statusText.Contains("Could not", StringComparison.OrdinalIgnoreCase) ||
                         statusText.Contains("Failed", StringComparison.OrdinalIgnoreCase);

        _notifyIcon.Icon = isWarning
            ? _warningIcon
            : (state != SessionState.Idle ? _activeIcon : _idleIcon);

        string tooltip = $"ConsoleMode Pro - {statusText}";
        if (tooltip.Length > 63)
        {
            tooltip = tooltip[..60] + "...";
        }

        _notifyIcon.Text = tooltip;
    }

    public void ShowNotification(string title, string message, bool isWarning = false)
    {
        if (_disposed || string.IsNullOrWhiteSpace(message))
        {
            return;
        }

        _notifyIcon.ShowBalloonTip(
            2500,
            title,
            message,
            isWarning ? Forms.ToolTipIcon.Warning : Forms.ToolTipIcon.Info);
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        _notifyIcon.Visible = false;
        _notifyIcon.Dispose();
        _idleIcon.Dispose();
        _activeIcon.Dispose();
        _warningIcon.Dispose();
        if (_idleHIcon != 0)
        {
            DestroyIcon(_idleHIcon);
        }

        if (_activeHIcon != 0)
        {
            DestroyIcon(_activeHIcon);
        }

        if (_warningHIcon != 0)
        {
            DestroyIcon(_warningHIcon);
        }
    }

    private static (Drawing.Icon Icon, nint Handle) CreateProgrammaticIcon(Drawing.Color ringColor)
    {
        using var bitmap = new Drawing.Bitmap(32, 32);
        using var g = Drawing.Graphics.FromImage(bitmap);
        g.SmoothingMode = Drawing.Drawing2D.SmoothingMode.AntiAlias;
        g.Clear(Drawing.Color.Transparent);

        using var bgBrush = new Drawing.SolidBrush(Drawing.Color.FromArgb(24, 27, 32));
        using var accentPen = new Drawing.Pen(ringColor, 2.5f);
        g.FillEllipse(bgBrush, 2, 2, 28, 28);
        g.DrawEllipse(accentPen, 2, 2, 28, 28);

        using var font = new Drawing.Font("Segoe UI", 10.5f, Drawing.FontStyle.Bold, Drawing.GraphicsUnit.Point);
        using var textBrush = new Drawing.SolidBrush(Drawing.Color.White);
        using var format = new Drawing.StringFormat
        {
            Alignment = Drawing.StringAlignment.Center,
            LineAlignment = Drawing.StringAlignment.Center
        };
        g.DrawString("40", font, textBrush, new Drawing.RectangleF(0, 1, 32, 31), format);

        nint hIcon = bitmap.GetHicon();
        Drawing.Icon icon = (Drawing.Icon)Drawing.Icon.FromHandle(hIcon).Clone();
        return (icon, hIcon);
    }

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DestroyIcon(nint hIcon);
}
