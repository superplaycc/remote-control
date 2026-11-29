using RemoteControl.WinUI;

var assertions = 0;
void Check(bool condition, string message)
{
    assertions++;
    if (!condition) throw new InvalidOperationException(message);
}
void Near(double actual, double expected, string message) =>
    Check(Math.Abs(actual - expected) < 1e-9, message);
void InvalidSize(int width, int height, double scale)
{
    try
    {
        DesktopPixelGeometry.PixelSizeToDip(width, height, scale);
        throw new InvalidOperationException($"Accepted invalid size {width} x {height} @ {scale}");
    }
    catch (ArgumentOutOfRangeException) { assertions++; }
}

foreach (var scale in new[] { 1.0, 1.25, 1.5, 2.0 })
{
    foreach (var (width, height) in new[] { (1280, 720), (1920, 1080), (2560, 1440),
        (2560, 1600), (1024, 768), (1080, 1920), (3440, 1440), (1, 1) })
    {
        var dip = DesktopPixelGeometry.PixelSizeToDip(width, height, scale);
        Near(dip.Width * scale, width, "physical width must be unchanged");
        Near(dip.Height * scale, height, "physical height must be unchanged");
        var center = DesktopPixelGeometry.Normalize(dip.Width / 2, dip.Height / 2, dip.Width, dip.Height);
        Check(center is not null, "center rejected");
        Near(center!.Value.X, 0.5, "center x");
        Near(center.Value.Y, 0.5, "center y");
        Check(DesktopPixelGeometry.Normalize(0, 0, dip.Width, dip.Height) == (0.0, 0.0), "top left rejected");
        Check(DesktopPixelGeometry.Normalize(dip.Width, dip.Height, dip.Width, dip.Height) == (1.0, 1.0),
            "bottom right rejected");
        Check(DesktopPixelGeometry.Normalize(-0.01, 0, dip.Width, dip.Height) is null, "left black bar accepted");
        Check(DesktopPixelGeometry.Normalize(0, -0.01, dip.Width, dip.Height) is null, "top black bar accepted");
        Check(DesktopPixelGeometry.Normalize(dip.Width + 0.01, 0, dip.Width, dip.Height) is null, "right black bar accepted");
        Check(DesktopPixelGeometry.Normalize(0, dip.Height + 0.01, dip.Width, dip.Height) is null, "bottom black bar accepted");
        // After scrolling, positions are supplied relative to the image, not viewport origin.
        var scrolled = DesktopPixelGeometry.Normalize(dip.Width * 0.75, dip.Height * 0.25, dip.Width, dip.Height);
        Near(scrolled!.Value.X, 0.75, "scrolled x");
        Near(scrolled.Value.Y, 0.25, "scrolled y");
    }
}

foreach (var invalid in new[] { double.NaN, double.PositiveInfinity, double.NegativeInfinity })
{
    Check(DesktopPixelGeometry.Normalize(invalid, 0, 1920, 1080) is null, "invalid pointer x");
    Check(DesktopPixelGeometry.Normalize(0, invalid, 1920, 1080) is null, "invalid pointer y");
    Check(DesktopPixelGeometry.Normalize(0, 0, invalid, 1080) is null, "invalid image width");
    Check(DesktopPixelGeometry.Normalize(0, 0, 1920, invalid) is null, "invalid image height");
    InvalidSize(1920, 1080, invalid);
}
foreach (var invalid in new[] { 0.0, -1.0 })
{
    Check(DesktopPixelGeometry.Normalize(0, 0, invalid, 1080) is null, "nonpositive width");
    Check(DesktopPixelGeometry.Normalize(0, 0, 1920, invalid) is null, "nonpositive height");
    InvalidSize(1920, 1080, invalid);
}
InvalidSize(0, 1080, 1);
InvalidSize(-1, 1080, 1);
InvalidSize(1920, 0, 1);
InvalidSize(1920, -1, 1);
InvalidSize(1920, 1080, double.Epsilon);

Console.WriteLine($"PASS desktop geometry: {assertions} assertions; physical pixel sizing at 100/125/150/200% DPI, portrait/ultrawide/16:10, boundaries, black bars, scroll-relative input, invalid values");
