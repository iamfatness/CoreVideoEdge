using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.VisualTree;
using CoreVideoEdge.Desktop.ViewModels;

namespace CoreVideoEdge.Desktop.Views;

public partial class MonitorView : UserControl
{
    public MonitorView()
    {
        InitializeComponent();
        SizeChanged += (_, _) => FitTiles();
        TileGrid.LayoutUpdated += (_, _) => FitTiles();
    }

    // Tiles scale with the window (owner 2026-11-09): every column count is
    // tried and the one giving the largest picture that fits BOTH the width
    // and the height wins, so all routed guests are on screen without
    // scrolling. Below a floor width the grid scrolls instead of shrinking
    // further. Tiles keep their slot order, so a tile never jumps when another
    // route changes.
    internal const double TileMargin = 8;      // 4 px each side (tile Margin)
    internal const double TileBorder = 2;      // 1 px each side (Button.tile BorderThickness)
    internal const double GridMargin = 24;     // ItemsControl Margin 12 each side
    internal const double MinTileWidth = 240;
    internal const double DefaultStrip = 64;   // status strip under the picture until measured

    private void FitTiles()
    {
        var panel = TileGrid.GetVisualDescendants().OfType<WrapPanel>().FirstOrDefault();
        var count = TileGrid.ItemCount;
        if (panel is null || count == 0 || Bounds.Width <= 0 || Bounds.Height <= 0) return;
        var item = BestItemWidth(count, Bounds.Width - GridMargin, Bounds.Height - GridMargin, StripHeight(panel));        if (Math.Abs(panel.ItemWidth - item) > 0.5) panel.ItemWidth = item;    }

    // The strip under the picture, measured directly on a laid-out tile (it can
    // wrap). Never infer it as tile height minus a computed picture height: the
    // tile's height is rounded to whole pixels, so that estimate moved with the
    // tile width and FitTiles flipped 440 -> 441 -> 440 on every layout pass
    // until Avalonia threw "Infinite layout loop detected" (live crash
    // 2026-11-27, 8 guests; MonitorLayoutSettlesTests).
    private static double StripHeight(WrapPanel panel)
    {
        var strip = panel.Children.FirstOrDefault()?.GetVisualDescendants()
            .OfType<ContentControl>().FirstOrDefault(c => c.Classes.Contains("strip"));
        var height = strip?.Bounds.Height ?? 0;
        return height > 0 && height < 400 ? height : DefaultStrip;
    }

    // Largest ItemWidth (picture 16:9 + strip, plus tile border and margin) for
    // `count` tiles in width x height. Pure: unit-tested.
    internal static double BestItemWidth(int count, double width, double height, double strip)
    {
        const double chrome = TileMargin + TileBorder;
        var best = MinTileWidth + TileMargin;
        for (var columns = 1; columns <= count; ++columns)
        {
            var rows = (int)Math.Ceiling(count / (double)columns);
            var byWidth = width / columns;
            // Room for the picture, in whole pixels: layout rounding rounds the
            // picture's height UP, so a fractional room overflowed 1 px per row.
            var pictureHeight = Math.Floor(height / rows - chrome - strip);
            var byHeight = pictureHeight * 16 / 9 + chrome;
            var item = Math.Floor(Math.Min(byWidth, byHeight));
            if (item > best) best = item;
        }
        return Math.Min(best, Math.Floor(width));
    }

    private void OnScrimPressed(object? sender, PointerPressedEventArgs e)
    {
        if (DataContext is MonitorViewModel vm) vm.FocusedTile = null;
    }

    private void OnFlyoutPressed(object? sender, PointerPressedEventArgs e) => e.Handled = true;
}
