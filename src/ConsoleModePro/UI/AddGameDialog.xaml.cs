using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using ConsoleModePro.Services.Interfaces;
using Microsoft.Win32;
using OpenFileDialog = Microsoft.Win32.OpenFileDialog;

namespace ConsoleModePro.UI;

public partial class AddGameDialog : Window
{
    private readonly IProcessWatcher _processWatcher;
    private readonly INativeEngineService _nativeEngine;
    private string _lastAutoFilledDisplayName = string.Empty;
    private string _candidateExePath = string.Empty;

    public AddGameDialog(IProcessWatcher processWatcher, INativeEngineService nativeEngine)
    {
        _processWatcher = processWatcher;
        _nativeEngine = nativeEngine;
        InitializeComponent();
        LoadRunningApps();
    }

    public string SelectedExeName { get; private set; } = string.Empty;
    public string SelectedDisplayName { get; private set; } = string.Empty;

    /// <summary>Full executable path when known (Browse, or resolved from the running process); otherwise empty.</summary>
    public string SelectedExePath { get; private set; } = string.Empty;

    internal static string ResolveExePathForName(string candidatePath, string exeName) =>
        !string.IsNullOrWhiteSpace(candidatePath) &&
        string.Equals(Path.GetFileName(candidatePath), Path.GetFileName(exeName?.Trim() ?? string.Empty), StringComparison.OrdinalIgnoreCase)
            ? candidatePath
            : string.Empty;

    private static string TryGetProcessPath(int processId)
    {
        try
        {
            using var proc = System.Diagnostics.Process.GetProcessById(processId);
            return proc.MainModule?.FileName ?? string.Empty;
        }
        catch
        {
            // Access denied (elevated / protected process) or process exited.
            return string.Empty;
        }
    }

    internal static (bool IsValid, string? NormalizedExe, string? ErrorMessage) ValidateExeInput(
        string? rawInput,
        Func<string, bool> isProtectedExecutable,
        bool showEmptyError)
    {
        string trimmed = rawInput?.Trim() ?? string.Empty;
        if (string.IsNullOrWhiteSpace(trimmed))
        {
            return (false, null, showEmptyError ? "Choose a running game or browse for a .exe file." : null);
        }

        string normalizedExe = Path.GetFileName(trimmed);
        if (!normalizedExe.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) ||
            string.IsNullOrWhiteSpace(Path.GetFileNameWithoutExtension(normalizedExe)) ||
            normalizedExe.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
        {
            return (false, null, "Please select a valid .exe executable name (for example, eldenring.exe).");
        }

        if (isProtectedExecutable(normalizedExe))
        {
            return (false, null, $"'{normalizedExe}' is protected and cannot be hooked by ConsoleMode Pro.");
        }

        return (true, normalizedExe, null);
    }

    private void LoadRunningApps()
    {
        IReadOnlyList<RunningAppInfo> apps = _processWatcher.GetRunningWindowedApps();
        RunningAppsList.ItemsSource = apps;
    }

    private void RefreshAppsButton_Click(object sender, RoutedEventArgs e)
    {
        LoadRunningApps();
    }

    private void BrowseExeButton_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog
        {
            Title = "Select Game Executable",
            Filter = "Executable files (*.exe)|*.exe",
            CheckFileExists = true
        };

        if (dialog.ShowDialog(this) == true)
        {
            string fileName = Path.GetFileName(dialog.FileName);
            _candidateExePath = dialog.FileName;
            ExeNameTextBox.Text = fileName;
            if (string.IsNullOrWhiteSpace(DisplayNameTextBox.Text) ||
                string.Equals(DisplayNameTextBox.Text.Trim(), _lastAutoFilledDisplayName, StringComparison.Ordinal))
            {
                string suggested = Path.GetFileNameWithoutExtension(fileName);
                DisplayNameTextBox.Text = suggested;
                _lastAutoFilledDisplayName = suggested;
            }
        }
    }

    private void RunningAppsList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (RunningAppsList.SelectedItem is RunningAppInfo app)
        {
            _candidateExePath = TryGetProcessPath(app.ProcessId);
            ExeNameTextBox.Text = app.ExeName;
            DisplayNameTextBox.Text = app.WindowTitle;
            _lastAutoFilledDisplayName = app.WindowTitle;
        }
    }

    private void RunningAppsList_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (RunningAppsList.SelectedItem is RunningAppInfo)
        {
            TryConfirmSelection();
        }
    }

    private void ExeNameTextBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        ValidateInput(showEmptyError: false);
    }

    private void AddButton_Click(object sender, RoutedEventArgs e)
    {
        TryConfirmSelection();
    }

    private void CancelButton_Click(object sender, RoutedEventArgs e)
    {
        DialogResult = false;
        Close();
    }

    private void TryConfirmSelection()
    {
        if (!ValidateInput(showEmptyError: true))
        {
            return;
        }

        string exeName = Path.GetFileName(ExeNameTextBox.Text.Trim());
        string displayName = string.IsNullOrWhiteSpace(DisplayNameTextBox.Text)
            ? Path.GetFileNameWithoutExtension(exeName)
            : DisplayNameTextBox.Text.Trim();

        SelectedExeName = exeName;
        SelectedDisplayName = displayName;
        SelectedExePath = ResolveExePathForName(_candidateExePath, exeName);
        DialogResult = true;
        Close();
    }

    private bool ValidateInput(bool showEmptyError)
    {
        (bool isValid, _, string? errorMessage) = ValidateExeInput(
            ExeNameTextBox.Text,
            _nativeEngine.IsProtectedExecutable,
            showEmptyError);

        if (!isValid)
        {
            if (!string.IsNullOrWhiteSpace(errorMessage))
            {
                ShowError(errorMessage);
            }
            else
            {
                ClearError();
            }

            return false;
        }

        ClearError();
        return true;
    }

    private void ShowError(string message)
    {
        ValidationErrorText.Text = message;
        ValidationErrorText.Visibility = Visibility.Visible;
    }

    private void ClearError()
    {
        ValidationErrorText.Text = string.Empty;
        ValidationErrorText.Visibility = Visibility.Collapsed;
    }
}
