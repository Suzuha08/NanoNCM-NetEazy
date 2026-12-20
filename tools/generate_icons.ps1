param(
    [Parameter(Mandatory=$true)][string]$NetEazyIconOut,
    [Parameter(Mandatory=$true)][string]$BtPanIconOut,
    [string]$PreviewPngOut = ""
)
Add-Type -AssemblyName System.Drawing

Add-Type -ReferencedAssemblies "System.Drawing" -TypeDefinition @"
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;

public static class OrigIconGen {
    static GraphicsPath RoundedRect(float x, float y, float w, float h, float r) {
        var gp = new GraphicsPath();
        float d = r * 2f;
        gp.AddArc(x, y, d, d, 180, 90);
        gp.AddArc(x + w - d, y, d, d, 270, 90);
        gp.AddArc(x + w - d, y + h - d, d, d, 0, 90);
        gp.AddArc(x, y + h - d, d, d, 90, 90);
        gp.CloseFigure();
        return gp;
    }

    static Bitmap MakeSquircleBase(Color topCol, Color botCol, Color rimTop, Color rimBot) {
        var bmp = new Bitmap(112, 112, PixelFormat.Format32bppPArgb);
        using (var g = Graphics.FromImage(bmp)) {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;
            g.Clear(Color.Transparent);

            // Standard NanoApps icon geometry: 88x88 squircle centered at (56, 50)
            float x = 12f, y = 6f, w = 88f, h = 88f, r = 22f;

            // Subtle drop shadow
            using (var shPath = RoundedRect(x, y + 3f, w, h, r))
            using (var shBr = new SolidBrush(Color.FromArgb(65, 0, 0, 0))) {
                g.FillPath(shBr, shPath);
            }

            // Main gradient body
            using (var path = RoundedRect(x, y, w, h, r))
            using (var br = new LinearGradientBrush(new PointF(56, y), new PointF(56, y + h), topCol, botCol)) {
                g.FillPath(br, path);
            }

            // Subtle top specular wash
            using (var gloss = RoundedRect(x + 1.5f, y + 1.5f, w - 3f, h * 0.48f, r - 1.5f))
            using (var gbr = new LinearGradientBrush(new PointF(56, y), new PointF(56, y + h * 0.5f),
                Color.FromArgb(42, 255, 255, 255), Color.FromArgb(0, 255, 255, 255))) {
                g.FillPath(gbr, gloss);
            }

            // Clean 1.5px inner rim
            using (var rim = RoundedRect(x + 0.75f, y + 0.75f, w - 1.5f, h - 1.5f, r - 0.75f))
            using (var rbr = new LinearGradientBrush(new PointF(56, y), new PointF(56, y + h), rimTop, rimBot))
            using (var pen = new Pen(rbr, 1.5f)) {
                g.DrawPath(pen, rim);
            }
        }
        return bmp;
    }

    public static Bitmap RenderNetEazy() {
        var bmp = MakeSquircleBase(
            Color.FromArgb(255, 198, 46, 74),
            Color.FromArgb(255, 118, 22, 46),
            Color.FromArgb(145, 255, 200, 210),
            Color.FromArgb(60, 255, 140, 160));
        using (var g = Graphics.FromImage(bmp)) {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;

            // Original minimalist beamed eighth-note centered around (56, 50)
            using (var br = new SolidBrush(Color.FromArgb(245, 255, 245, 247)))
            using (var stemPen = new Pen(Color.FromArgb(245, 255, 245, 247), 4.6f) { StartCap = LineCap.Round, EndCap = LineCap.Round }) {
                // Left & right stems
                g.DrawLine(stemPen, 47.0f, 34.5f, 47.0f, 62.5f);
                g.DrawLine(stemPen, 69.5f, 30.5f, 69.5f, 58.0f);

                // Angled top beam polygon
                PointF[] beam = new PointF[] {
                    new PointF(44.7f, 32.0f),
                    new PointF(71.8f, 27.6f),
                    new PointF(71.8f, 35.8f),
                    new PointF(44.7f, 40.2f)
                };
                g.FillPolygon(br, beam);

                // Two tilted elliptical noteheads
                var st1 = g.Save();
                g.TranslateTransform(41.5f, 63.5f);
                g.RotateTransform(-20f);
                g.FillEllipse(br, -8.0f, -5.8f, 16.0f, 11.6f);
                g.Restore(st1);

                var st2 = g.Save();
                g.TranslateTransform(64.0f, 59.0f);
                g.RotateTransform(-20f);
                g.FillEllipse(br, -8.0f, -5.8f, 16.0f, 11.6f);
                g.Restore(st2);
            }
        }
        return bmp;
    }

    public static Bitmap RenderBtPan() {
        var bmp = MakeSquircleBase(
            Color.FromArgb(255, 58, 108, 198),
            Color.FromArgb(255, 28, 56, 128),
            Color.FromArgb(145, 195, 222, 255),
            Color.FromArgb(60, 120, 170, 255));
        using (var g = Graphics.FromImage(bmp)) {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.PixelOffsetMode = PixelOffsetMode.HighQuality;

            // Original clean geometric Bluetooth rune dead-centered at (56, 50)
            float cx = 56.0f, cy = 50.0f;
            using (var pen = new Pen(Color.FromArgb(245, 245, 250, 255), 4.2f) {
                StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round
            }) {
                PointF[] rune = new PointF[] {
                    new PointF(cx - 11.0f, cy - 10.5f),
                    new PointF(cx + 11.0f, cy + 10.0f),
                    new PointF(cx,         cy + 20.5f),
                    new PointF(cx,         cy - 20.5f),
                    new PointF(cx + 11.0f, cy - 10.0f),
                    new PointF(cx - 11.0f, cy + 10.5f)
                };
                g.DrawLines(pen, rune);
            }
        }
        return bmp;
    }

    public static void SaveIconBin(Bitmap bmp, string outPath) {
        var rect = new Rectangle(0, 0, 112, 112);
        var data = bmp.LockBits(rect, ImageLockMode.ReadOnly, PixelFormat.Format32bppPArgb);
        byte[] px = new byte[112 * 112 * 4];
        Marshal.Copy(data.Scan0, px, 0, px.Length);
        bmp.UnlockBits(data);

        using (var fs = File.Create(outPath))
        using (var bw = new BinaryWriter(fs)) {
            bw.Write((uint)0x00011888);
            bw.Write((uint)0x002001C0);
            bw.Write((uint)0);
            bw.Write((uint)0);
            bw.Write((uint)112);
            bw.Write((uint)112);
            bw.Write((uint)0x0DAD0151);
            bw.Write((uint)px.Length);
            bw.Write(px);
        }
    }

    public static void SavePreview(Bitmap a, Bitmap b, string pngPath) {
        using (var canvas = new Bitmap(280, 148, PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(canvas)) {
            g.Clear(Color.FromArgb(255, 22, 17, 19));
            g.DrawImage(a, 20, 18);
            g.DrawImage(b, 148, 18);
            canvas.Save(pngPath, ImageFormat.Png);
        }
    }
}
"@

$a = [OrigIconGen]::RenderNetEazy()
$b = [OrigIconGen]::RenderBtPan()
[OrigIconGen]::SaveIconBin($a, $NetEazyIconOut)
[OrigIconGen]::SaveIconBin($b, $BtPanIconOut)
if ($PreviewPngOut) { [OrigIconGen]::SavePreview($a, $b, $PreviewPngOut) }
$a.Dispose(); $b.Dispose()
Write-Host "Generated original NetEazy & BT PAN icons."