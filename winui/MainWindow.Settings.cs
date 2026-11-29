using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media;
using Windows.System;

namespace RemoteControl.WinUI;

public sealed partial class MainWindow
{
    private void SettingsCategoryList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // The transport, diagnostics and log views remain configurable. Server
        // and media defaults are compiled into the client instead of exposed here.
        if (SettingsRelayPage is null || SettingsDiagnosticsPage is null || SettingsLogsPage is null) return;
        var pages = new FrameworkElement[] { SettingsRelayPage, SettingsDiagnosticsPage, SettingsLogsPage };
        var selected = Math.Clamp(SettingsCategoryList.SelectedIndex, 0, pages.Length - 1);
        for (var i = 0; i < pages.Length; i++)
            pages[i].Visibility = i == selected ? Visibility.Visible : Visibility.Collapsed;
    }

    private void SettingsButton_Click(object sender, RoutedEventArgs e)
    {
        if (_mainClosing || SettingsView.Visibility == Visibility.Visible) return;
        // Retain views so values and selected category survive navigation.
        // Switching views never stops/restarts the connection.
        ControlRail.Visibility = Visibility.Collapsed;
        SettingsView.Visibility = Visibility.Visible;
        SettingsView.UpdateLayout();
        SettingsBackButton.Focus(FocusState.Programmatic);
    }

    private void SettingsBackButton_Click(object sender, RoutedEventArgs e) => ReturnFromSettings();

    private void ReturnFromSettings()
    {
        if (_mainClosing || SettingsView.Visibility != Visibility.Visible) return;
        SettingsView.Visibility = Visibility.Collapsed;
        ControlRail.Visibility = Visibility.Visible;
        ControlRail.UpdateLayout();
        SettingsButton.Focus(FocusState.Programmatic);
    }

    private void SettingsBackAccelerator_Invoked(KeyboardAccelerator sender, KeyboardAcceleratorInvokedEventArgs e)
    {
        if (SettingsView.Visibility != Visibility.Visible) return;
        ReturnFromSettings();
        e.Handled = true;
    }

    private void SettingsView_KeyDown(object sender, KeyRoutedEventArgs e)
    {
        if (e.Handled || e.Key != VirtualKey.Escape) return;
        // Leave Escape/cancel in editable controls and dropdowns to the control.
        for (var source = e.OriginalSource as DependencyObject; source is not null; source = VisualTreeHelper.GetParent(source))
        {
            if (source is TextBox or PasswordBox or ComboBox) return;
            if (source == SettingsView) break;
        }
        ReturnFromSettings();
        e.Handled = true;
    }
}
