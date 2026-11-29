namespace RemoteControl.WinUI;

/// <summary>Pixel-exact desktop presentation and image-relative pointer mapping.</summary>
internal static class DesktopPixelGeometry
{
    /// <summary>Converts decoded physical pixels to DIPs without resizing the image.</summary>
    internal static (double Width, double Height) PixelSizeToDip(int width, int height, double rasterScale)
    {
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(width);
        ArgumentOutOfRangeException.ThrowIfNegativeOrZero(height);
        if (!double.IsFinite(rasterScale) || rasterScale <= 0)
            throw new ArgumentOutOfRangeException(nameof(rasterScale));

        var dipWidth = width / rasterScale;
        var dipHeight = height / rasterScale;
        if (!double.IsFinite(dipWidth) || !double.IsFinite(dipHeight) || dipWidth <= 0 || dipHeight <= 0)
            throw new ArgumentOutOfRangeException(nameof(rasterScale));
        return (dipWidth, dipHeight);
    }

    /// <summary>Maps image-relative coordinates; surrounding letterbox space is not input.</summary>
    internal static (double X, double Y)? Normalize(double pointerX, double pointerY,
        double imageWidthDip, double imageHeightDip)
    {
        if (!double.IsFinite(pointerX) || !double.IsFinite(pointerY) ||
            !double.IsFinite(imageWidthDip) || !double.IsFinite(imageHeightDip) ||
            imageWidthDip <= 0 || imageHeightDip <= 0 ||
            pointerX < 0 || pointerY < 0 || pointerX > imageWidthDip || pointerY > imageHeightDip)
            return null;
        return (pointerX / imageWidthDip, pointerY / imageHeightDip);
    }
}
