using Microsoft.UI.Xaml;

namespace RemoteControl.WinUI;

public partial class App : Application
{
    private Window? _window;

    public App()
    {
        UnhandledException += (_, e) => WriteStartupError(e.Exception);
        try { InitializeComponent(); }
        catch (Exception ex) { WriteStartupError(ex); throw; }
    }

    private static void WriteStartupError(Exception error)
    {
        try
        {
            var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "RelayControl");
            Directory.CreateDirectory(directory);
            File.AppendAllText(Path.Combine(directory, "startup.log"), $"{DateTimeOffset.Now:O} {error}\n");
            foreach (System.Collections.DictionaryEntry detail in error.Data)
                File.AppendAllText(Path.Combine(directory, "startup.log"), $"{detail.Key}: {detail.Value}\n");
        }
        catch { }
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        try
        {
            if (!ClientSingleInstance.TryAcquire()) { Exit(); return; }
            _window = new MainWindow();
            _window.Activate();
        }
        catch (Exception ex) { WriteStartupError(ex); throw; }
    }
}
