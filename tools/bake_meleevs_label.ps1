# Bakes the "MeleeVS" row label for the VS Mode menu (sourceport/game/meleevs/mu_meleevs_label_art.h).
# Same geometry and IA4 layout as tools/bake_online_labels.py (176x30, 16x supersampling, cap 19, baseline 24,
# fill expanded .125, outline 1.5, alpha in the high nibble and intensity in the low one, GX 8x4 tiles), drawn with
# Windows' own Arial Bold (the Python script needs Pillow and macOS's Helvetica Neue). No game pixels are baked.
# Usage: powershell -NoProfile -File tools/bake_meleevs_label.ps1 [-Word MeleeVS] [-Preview out.png]
param(
    [string]$Word = 'MeleeVS',
    [string]$Output = (Join-Path $PSScriptRoot '..\sourceport\game\meleevs\mu_meleevs_label_art.h'),
    [string]$Preview = ''
)
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Text;

public static class MeleeVsLabel
{
    const int W = 176, H = 30, S = 16;

    static byte[] Coverage(GraphicsPath path, float penTexels)
    {
        using (var bmp = new Bitmap(W * S, H * S, PixelFormat.Format32bppArgb))
        {
            using (var g = Graphics.FromImage(bmp))
            {
                g.Clear(Color.Black);
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.FillPath(Brushes.White, path);
                if (penTexels > 0)
                {
                    using (var pen = new Pen(Color.White, penTexels * S * 2) { LineJoin = LineJoin.Round })
                        g.DrawPath(pen, path);
                }
            }
            var data = bmp.LockBits(new Rectangle(0, 0, bmp.Width, bmp.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            var raw = new byte[data.Stride * bmp.Height];
            System.Runtime.InteropServices.Marshal.Copy(data.Scan0, raw, 0, raw.Length);
            bmp.UnlockBits(data);
            var result = new byte[W * H];
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                {
                    int sum = 0;
                    for (int j = 0; j < S; j++)
                        for (int i = 0; i < S; i++)
                            sum += raw[(y * S + j) * data.Stride + (x * S + i) * 4];   // blue channel of white-on-black
                    result[y * W + x] = (byte)(sum / (S * S));
                }
            return result;
        }
    }

    public static string Bake(string word, string previewPath)
    {
        using (var family = new FontFamily("Arial"))
        using (var path = new GraphicsPath())
        {
            // cap height 19 texels: Arial's capital H is 1467 of 2048 em units tall
            float em = 19f * S * 2048f / 1467f;
            float ascent = em * family.GetCellAscent(FontStyle.Bold) / family.GetEmHeight(FontStyle.Bold);
            path.AddString(word, family, (int)FontStyle.Bold, em, new PointF(0, 24f * S - ascent), StringFormat.GenericTypographic);
            RectangleF box = path.GetBounds();
            using (var move = new Matrix())
            {
                move.Translate((W * S - box.Width) / 2f - box.X, 0);
                path.Transform(move);
            }
            if (box.Width + 2 * 1.5f * S >= W * S) throw new Exception(word + " is too wide for the texture");
            var fill = Coverage(path, .125f);
            var outline = Coverage(path, 1.625f);
            var linear = new byte[W * H];
            for (int i = 0; i < linear.Length; i++)
            {
                int a = Math.Max(outline[i], fill[i]);
                int alpha = (int)Math.Round(a * 15.0 / 255.0);
                int intensity = a > 0 ? Math.Min(15, (int)Math.Round(fill[i] * 15.0 / a)) : 0;
                linear[i] = alpha > 0 ? (byte)(alpha << 4 | intensity) : (byte)0;
            }
            var tiled = new byte[W * 32];
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                    tiled[((y / 4) * (W / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8] = linear[y * W + x];
            if (!string.IsNullOrEmpty(previewPath))
            {
                // the unselected row's colours (as tools/bake_online_labels.py simulates them), 4x
                using (var img = new Bitmap(W * 4, H * 4))
                {
                    for (int y = 0; y < H * 4; y++)
                        for (int x = 0; x < W * 4; x++)
                        {
                            int v = linear[(y / 4) * W + x / 4];
                            double a = (v >> 4) / 15.0, t = (v & 15) / 15.0;
                            double r = 191 * t + 6 * (1 - t), gg = 146 * t + 3 * (1 - t), b = 51 * t + 0 * (1 - t);
                            img.SetPixel(x, y, Color.FromArgb((int)(r * a + 8 * (1 - a)), (int)(gg * a + 10 * (1 - a)), (int)(b * a + 23 * (1 - a))));
                        }
                    img.Save(previewPath, ImageFormat.Png);
                }
            }
            var sb = new StringBuilder();
            sb.Append("/* Generated by tools/bake_meleevs_label.ps1; do not edit. System font (Arial Bold) only, no game pixels. */\n");
            sb.Append("#ifndef MU_MELEEVS_LABEL_ART_H\n#define MU_MELEEVS_LABEL_ART_H\n");
            sb.Append("#include \"../shim/mu_menu_label_art.h\"\n");
            sb.Append("static const unsigned char mu_baked_meleevs[MU_LABEL_BYTES] __attribute__((aligned(32))) = {\n");
            for (int i = 0; i < tiled.Length; i += 32)
            {
                sb.Append("    ");
                for (int j = 0; j < 32; j++) sb.Append("0x").Append(tiled[i + j].ToString("x2")).Append(',');
                sb.Append('\n');
            }
            sb.Append("};\n#endif\n");
            return sb.ToString();
        }
    }
}
'@
$text = [MeleeVsLabel]::Bake($Word, $Preview)
[System.IO.File]::WriteAllText([System.IO.Path]::GetFullPath($Output), $text.Replace("`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
Write-Host "wrote $Output ($($text.Length) chars)"
