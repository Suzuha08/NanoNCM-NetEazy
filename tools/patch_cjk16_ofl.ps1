param(
    [Parameter(Mandatory=$true)][string]$InputFontBin,
    [Parameter(Mandatory=$true)][string]$OutputFontBin,
    [string]$OflFontPath = "C:\Windows\Fonts\Noto Sans SC Medium (TrueType).otf"
)
Add-Type -AssemblyName PresentationCore
Add-Type -AssemblyName PresentationFramework
Add-Type -AssemblyName WindowsBase

Add-Type -ReferencedAssemblies @("PresentationCore","PresentationFramework","WindowsBase") -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

public class OflGlyphRec {
    public int Cp;
    public uint Adv16;
    public ushort W, H;
    public short Ox, Oy;
    public byte[] Bmp4;
}

public static class OflFontPatcher {
    public static void Run(string srcPath, string dstPath, string otfPath) {
        if (!File.Exists(otfPath)) throw new FileNotFoundException("OFL font not found", otfPath);
        byte[] orig = File.ReadAllBytes(srcPath);
        if (orig[0] != 'N' || orig[1] != 'F' || orig[2] != 'T' || orig[3] != '1')
            throw new Exception("Input is not a valid NFT1 font");

        ushort px = BitConverter.ToUInt16(orig, 4);
        ushort lh = BitConverter.ToUInt16(orig, 6);
        short bl = BitConverter.ToInt16(orig, 8);
        uint cnum = BitConverter.ToUInt32(orig, 16);
        uint dscOff = BitConverter.ToUInt32(orig, 20);
        uint cmapOff = BitConverter.ToUInt32(orig, 24);
        uint bmpOff = BitConverter.ToUInt32(orig, 32);
        sbyte ulPos = (sbyte)orig[40];
        byte ulThick = orig[41];

        var dict = new SortedDictionary<int, OflGlyphRec>();
        for (uint ci = 0; ci < cnum; ci++) {
            int co = (int)(cmapOff + ci * 16);
            uint rs = BitConverter.ToUInt32(orig, co);
            ushort gidStart = BitConverter.ToUInt16(orig, co + 6);
            uint lo = BitConverter.ToUInt32(orig, co + 8);
            ushort ll = BitConverter.ToUInt16(orig, co + 12);
            for (int k = 0; k < ll; k++) {
                int cp = (int)(rs + BitConverter.ToUInt16(orig, (int)(lo + k * 2)));
                int gid = gidStart + k;
                int dOff = (int)(dscOff + gid * 16);
                uint bidx = BitConverter.ToUInt32(orig, dOff);
                uint adv = BitConverter.ToUInt32(orig, dOff + 4);
                ushort bw = BitConverter.ToUInt16(orig, dOff + 8);
                ushort bh = BitConverter.ToUInt16(orig, dOff + 10);
                short ox = BitConverter.ToInt16(orig, dOff + 12);
                short oy = BitConverter.ToInt16(orig, dOff + 14);
                int nbytes = (bw * bh + 1) / 2;
                byte[] bmp4 = new byte[nbytes];
                if (nbytes > 0) Array.Copy(orig, (int)(bmpOff + bidx), bmp4, 0, nbytes);
                dict[cp] = new OflGlyphRec { Cp = cp, Adv16 = adv, W = bw, H = bh, Ox = ox, Oy = oy, Bmp4 = bmp4 };
            }
        }

        var missing = new SortedSet<int>();
        var enc = Encoding.GetEncoding(932);
        byte[] pair = new byte[2];
        for (int hi = 0x81; hi <= 0xEA; hi++) {
            if (hi > 0x9F && hi < 0xE0) continue;
            for (int lo = 0x40; lo <= 0xFC; lo++) {
                if (lo == 0x7F) continue;
                pair[0] = (byte)hi; pair[1] = (byte)lo;
                string s = enc.GetString(pair);
                if (s.Length == 1) {
                    int cp = s[0];
                    if (cp != 0xFFFD && cp >= 0x20 && !dict.ContainsKey(cp)) missing.Add(cp);
                }
            }
        }
        foreach (int c in new int[] { 0x982C,0x6357,0x5861,0x525D,0x541E,0x5699,0x4FF1,0x91AC,0x9EB5,0x9AD9,0xFA11,0x301C,0x266A,0x266B,0x266C,0x266D,0x266F,0x30FB,0x30FC,0x3005,0x30F6,0x30F5,0x3006,0x3007 }) {
            if (!dict.ContainsKey(c)) missing.Add(c);
        }

        var gtf = new GlyphTypeface(new Uri("file:///" + otfPath.Replace('\\', '/')));
        string famDir = Path.GetDirectoryName(otfPath).Replace('\\', '/');
        string famName = gtf.FamilyNames[CultureInfo.GetCultureInfo("en-US")];
        var ff = new FontFamily(new Uri("file:///" + famDir + "/"), "./#" + famName);
        var tf = new Typeface(ff, gtf.Style, gtf.Weight, gtf.Stretch);

        const int CW = 32, CH = 32;
        const double DRAW_X = 6.0, DRAW_Y = 6.0, FONT_EM = 15.8;
        var rtb = new RenderTargetBitmap(CW, CH, 96, 96, PixelFormats.Pbgra32);
        byte[] pixels = new byte[CW * CH * 4];
        var dv = new DrawingVisual();
        TextOptions.SetTextRenderingMode(dv, TextRenderingMode.Grayscale);
        TextOptions.SetTextFormattingMode(dv, TextFormattingMode.Ideal);

        int added = 0;
        foreach (int cp in missing) {
            if (!gtf.CharacterToGlyphMap.ContainsKey(cp)) continue;
            string ch = char.ConvertFromUtf32(cp);
            var ft = new FormattedText(ch, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, tf, FONT_EM, Brushes.White, 1.0);
            double baselineY = DRAW_Y + ft.Baseline;

            using (var dc = dv.RenderOpen()) {
                dc.DrawRectangle(Brushes.Black, null, new Rect(0, 0, CW, CH));
                dc.DrawText(ft, new Point(DRAW_X, DRAW_Y));
            }
            rtb.Clear();
            rtb.Render(dv);
            rtb.CopyPixels(pixels, CW * 4, 0);

            int minX = CW, minY = CH, maxX = -1, maxY = -1;
            for (int y = 0; y < CH; y++) {
                for (int x = 0; x < CW; x++) {
                    if (pixels[(y * CW + x) * 4 + 2] >= 8) {
                        if (x < minX) minX = x;
                        if (x > maxX) maxX = x;
                        if (y < minY) minY = y;
                        if (y > maxY) maxY = y;
                    }
                }
            }
            if (maxX < minX) continue;
            int w = maxX - minX + 1, h = maxY - minY + 1;
            if (w > 20 || h > 20) continue;

            short ox = (short)Math.Round(minX - DRAW_X);
            short oy = (short)Math.Round(baselineY - (maxY + 1));
            if (oy < -4) oy = -4;
            if (oy + h > 17) oy = (short)(17 - h);
            if (ox < 0) ox = 0;

            uint adv16 = (uint)Math.Round(Math.Max(ft.WidthIncludingTrailingWhitespace, 16.0) * 16.0);
            if (cp >= 0x3000 && cp <= 0x9FFF) adv16 = 256;

            int npix = w * h;
            byte[] bmp4 = new byte[(npix + 1) / 2];
            int pi = 0;
            for (int y = minY; y <= maxY; y++) {
                for (int x = minX; x <= maxX; x++) {
                    int q = (pixels[(y * CW + x) * 4 + 2] * 15 + 127) / 255;
                    if (q > 15) q = 15;
                    if ((pi & 1) == 0) bmp4[pi >> 1] = (byte)(q << 4);
                    else bmp4[pi >> 1] |= (byte)q;
                    pi++;
                }
            }
            dict[cp] = new OflGlyphRec { Cp = cp, Adv16 = adv16, W = (ushort)w, H = (ushort)h, Ox = ox, Oy = oy, Bmp4 = bmp4 };
            added++;
        }

        var list = new List<OflGlyphRec>(dict.Values);
        var bmpStream = new MemoryStream();
        var dscStream = new MemoryStream();
        dscStream.Write(new byte[16], 0, 16);
        foreach (var g in list) {
            uint bidx = (uint)bmpStream.Length;
            if (g.Bmp4.Length > 0) bmpStream.Write(g.Bmp4, 0, g.Bmp4.Length);
            dscStream.Write(BitConverter.GetBytes(bidx), 0, 4);
            dscStream.Write(BitConverter.GetBytes(g.Adv16), 0, 4);
            dscStream.Write(BitConverter.GetBytes(g.W), 0, 2);
            dscStream.Write(BitConverter.GetBytes(g.H), 0, 2);
            dscStream.Write(BitConverter.GetBytes(g.Ox), 0, 2);
            dscStream.Write(BitConverter.GetBytes(g.Oy), 0, 2);
        }

        var cmapMeta = new List<Tuple<uint, ushort, ushort, uint, ushort>>();
        var listsStream = new MemoryStream();
        int idx = 0;
        while (idx < list.Count) {
            int start = list[idx].Cp, j = idx;
            while (j < list.Count && list[j].Cp - start < 65535) j++;
            uint loff = (uint)listsStream.Length;
            int cnt = j - idx, span = (list[j - 1].Cp - start) + 1;
            for (int k = idx; k < j; k++) listsStream.Write(BitConverter.GetBytes((ushort)(list[k].Cp - start)), 0, 2);
            cmapMeta.Add(Tuple.Create((uint)start, (ushort)span, (ushort)(idx + 1), loff, (ushort)cnt));
            idx = j;
        }

        uint newDscOff = 44;
        uint newCmapOff = newDscOff + (uint)dscStream.Length;
        uint newListOff = newCmapOff + (uint)(cmapMeta.Count * 16);
        uint newBmpOff = (uint)((newListOff + (uint)listsStream.Length + 3u) & ~3u);
        uint newBmpSz = (uint)bmpStream.Length;
        if (newBmpOff > 262144) throw new Exception("Metadata exceeds 256KB part-0 limit: " + newBmpOff);

        using (var fs = File.Create(dstPath))
        using (var bw = new BinaryWriter(fs)) {
            bw.Write(Encoding.ASCII.GetBytes("NFT1"));
            bw.Write(px); bw.Write(lh); bw.Write(bl);
            bw.Write((byte)4); bw.Write((byte)0);
            bw.Write((uint)list.Count); bw.Write((uint)cmapMeta.Count);
            bw.Write(newDscOff); bw.Write(newCmapOff); bw.Write(newListOff);
            bw.Write(newBmpOff); bw.Write(newBmpSz);
            bw.Write(ulPos); bw.Write(ulThick); bw.Write((ushort)0);
            bw.Write(dscStream.ToArray());
            foreach (var cm in cmapMeta) {
                bw.Write(cm.Item1); bw.Write(cm.Item2); bw.Write(cm.Item3);
                bw.Write(newListOff + cm.Item4); bw.Write(cm.Item5);
                bw.Write((byte)3); bw.Write((byte)0);
            }
            bw.Write(listsStream.ToArray());
            while (fs.Position < newBmpOff) bw.Write((byte)0);
            bw.Write(bmpStream.ToArray());
        }
        Console.WriteLine(string.Format("OFL cjk16.bin built: added={0} total={1} meta={2}/262144 size={3}",
            added, list.Count, newBmpOff, newBmpOff + newBmpSz));
    }
}
"@
[OflFontPatcher]::Run($InputFontBin, $OutputFontBin, $OflFontPath)