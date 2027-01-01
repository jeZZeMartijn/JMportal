// TrackpadNumpad (visuele debug-versie)
//
// Vereist: Windows-instelling "Tikken om te klikken" UIT.
//
// Toont een canvas die de trackpad-oppervlakte representeert: een 3x3-raster met
// cijfers, een live blauwe stip zolang je een vinger op het pad houdt, en een groene
// stip + toast bij een herkende tik. Log eronder voor de ruwe details.

using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace TrackpadNumpad
{
    internal static class Program
    {
        [STAThread]
        private static void Main()
        {

            var result = MessageBox.Show(
                "BELANGRIJK!\n\n" +
                "Voor TrackpadNumpad moet de instelling:\n\n" +
                "\"Tik met één vinger om eenmaal te klikken\"\n\n" +
                "UIT staan.\n\n" +
                "Zet deze uit voordat je het programma gebruikt.\n" +
                "Anders kunnen crashes, dubbele invoer of onverwacht gedrag optreden.\n\n" +

                "Locatie:\n" +
                "Instellingen > Bluetooth en apparaten > Touchpad > Tikken\n\n" +
                "Zoek de instelling:\n" +
                "\"Tik met één vinger om eenmaal te klikken\"\n\n" +
                "Staat deze instelling uit? Klik dan ja en ga verder",
                "TrackpadNumpad",
                MessageBoxButtons.YesNo,
                MessageBoxIcon.Warning);

            if (result != DialogResult.Yes)
                return;

            ApplicationConfiguration.Initialize();
            Application.Run(new MainForm());
        }
            

    }

    internal class MainForm : Form
    {
        private const int TapMaxDurationMs = 350;
        private const int TapMaxMovement = 250; // logische HID-eenheden - hoger = ruimer voordat het als swipe telt

        private readonly Dictionary<int, ContactState> _activeContacts = new();
        private readonly System.Windows.Forms.Timer _staleContactCleaner;
        private int _logicalMaxX = -1;
        private int _logicalMaxY = -1;

        private TouchCanvas _canvas = null!;
        private ListBox _log = null!;
        private Label _status = null!;
        private Label _durationLabel = null!;
        private Panel _editView = null!, _liveView = null!, _debugView = null!, _creditsView = null!;
        private ToolStripMenuItem _menuEdit = null!, _menuLiveView = null!, _menuDebug = null!, _menuCredits = null!;

        private class ContactState
        {
            public DateTime StartTime;
            public int StartX;
            public int StartY;
            public int LastX;
            public int LastY;
        }

        public MainForm()
        {
            Text = "TrackpadNumpad";
            Width = 620;
            Height = 760;
            StartPosition = FormStartPosition.CenterScreen;

            _staleContactCleaner = new System.Windows.Forms.Timer { Interval = 200 };
            _staleContactCleaner.Tick += (_, _) => CleanupStaleContacts();
            _staleContactCleaner.Start();

            // --- Menubalk bovenin, zoals Word/Excel: kopjes die tussen vaste views wisselen ---
            var menu = new MenuStrip();
            _menuEdit = new ToolStripMenuItem("Edit");
            _menuLiveView = new ToolStripMenuItem("LiveView");
            _menuDebug = new ToolStripMenuItem("Debugging");
            _menuCredits = new ToolStripMenuItem("Credits");

            _menuEdit.Click += (_, _) => ShowView(_editView, _menuEdit);
            _menuLiveView.Click += (_, _) => ShowView(_liveView, _menuLiveView);
            _menuDebug.Click += (_, _) => ShowView(_debugView, _menuDebug);
            _menuCredits.Click += (_, _) => ShowView(_creditsView, _menuCredits);

            menu.Items.Add(_menuEdit);
            menu.Items.Add(_menuLiveView);
            menu.Items.Add(_menuDebug);
            menu.Items.Add(_menuCredits);
            MainMenuStrip = menu;

            // --- Inhoud van elke view opbouwen ---
            var contentHost = new Panel { Dock = DockStyle.Fill };

            BuildEditView();
            BuildLiveView();
            BuildDebugView();
            BuildCreditsView();

            contentHost.Controls.Add(_creditsView);
            contentHost.Controls.Add(_debugView);
            contentHost.Controls.Add(_liveView);
            contentHost.Controls.Add(_editView);

            Controls.Add(contentHost);
            Controls.Add(menu);

            ShowView(_editView, _menuEdit); // gebruiksvriendelijk: direct het bewerkscherm, geen debug-gedoe
        }

        private void ShowView(Panel view, ToolStripMenuItem activeItem)
        {
            _editView.Visible = view == _editView;
            _liveView.Visible = view == _liveView;
            _debugView.Visible = view == _debugView;
            _creditsView.Visible = view == _creditsView;

            foreach (ToolStripMenuItem item in new[] { _menuEdit, _menuLiveView, _menuDebug, _menuCredits })
                item.Font = new Font(item.Font, item == activeItem ? FontStyle.Bold : FontStyle.Regular);
        }

        private (int rows, int cols) AskGridSize()
        {
            using var dialog = new Form
            {
                Text = "Raster grootte",
                Width = 300,
                Height = 170,
                StartPosition = FormStartPosition.CenterParent,
                FormBorderStyle = FormBorderStyle.FixedDialog,
                MaximizeBox = false,
                MinimizeBox = false
            };
            var rowsLabel = new Label { Text = "Rijen:", Left = 20, Top = 20, Width = 60 };
            var rowsBox = new NumericUpDown { Left = 90, Top = 18, Width = 60, Minimum = 1, Maximum = 8, Value = 3 };
            var colsLabel = new Label { Text = "Kolommen:", Left = 20, Top = 55, Width = 60 };
            var colsBox = new NumericUpDown { Left = 90, Top = 53, Width = 60, Minimum = 1, Maximum = 8, Value = 3 };
            var okButton = new Button { Text = "OK", Left = 90, Top = 95, Width = 75, DialogResult = DialogResult.OK };
            dialog.Controls.Add(rowsLabel);
            dialog.Controls.Add(rowsBox);
            dialog.Controls.Add(colsLabel);
            dialog.Controls.Add(colsBox);
            dialog.Controls.Add(okButton);
            dialog.AcceptButton = okButton;

            if (dialog.ShowDialog(this) == DialogResult.OK)
                return ((int)rowsBox.Value, (int)colsBox.Value);
            return (0, 0);
        }

        private void BuildEditView()
        {
            _editView = new Panel { Dock = DockStyle.Fill, Visible = false };

            var hint = new Label
            {
                Dock = DockStyle.Top,
                Height = 30,
                Text = "Sleep op een lege plek om een nieuwe zone te tekenen, of klik '+ Nieuwe zone'. Sleep een optie uit het palet erop, versleep/vergroot met de blauwe vierkantjes, rechtsklik om te verwijderen.",
                Font = new Font("Segoe UI", 8.5f),
                Padding = new Padding(8, 6, 8, 0)
            };

            string[] items =
            {
                "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
                "+", "-", "*", "/", ".", ",",
                "Enter", "Backspace", "Tab", "Space", "Left", "Right", "Up", "Down", "Delete", "Escape"
            };

            var palette = new FlowLayoutPanel
            {
                Dock = DockStyle.Top,
                Height = 170,
                Padding = new Padding(8),
                AutoScroll = true,
                BorderStyle = BorderStyle.FixedSingle
            };

            foreach (var item in items)
            {
                var b = new Button
                {
                    Text = item,
                    Width = item.Length > 2 ? 90 : 50,
                    Height = 44,
                    Font = new Font("Segoe UI", 11, FontStyle.Bold),
                    Margin = new Padding(3)
                };
                b.MouseDown += (_, _) => b.DoDragDrop(item, DragDropEffects.Copy);
                palette.Controls.Add(b);
            }

            var designerCanvas = new ZoneDesignerCanvas
            {
                Dock = DockStyle.Fill,
                BackColor = Color.White,
                AllowDrop = true,
                Margin = new Padding(8)
            };

            var toolbar = new FlowLayoutPanel
            {
                Dock = DockStyle.Top,
                Height = 40,
                Padding = new Padding(8, 4, 8, 4)
            };
            var addZoneButton = new Button { Text = "+ Nieuwe zone", Width = 120, Height = 30 };
            addZoneButton.Click += (_, _) => designerCanvas.AddNewZoneAuto();

            var gridButton = new Button { Text = "Raster genereren...", Width = 130, Height = 30 };
            gridButton.Click += (_, _) =>
            {
                var (rows, cols) = AskGridSize();
                if (rows > 0 && cols > 0)
                {
                    if (ZoneConfig.Zones.Count == 0 ||
                        MessageBox.Show("Dit vervangt al je huidige zones door een nieuw raster. Doorgaan?",
                            "Bevestigen", MessageBoxButtons.YesNo) == DialogResult.Yes)
                    {
                        designerCanvas.GenerateGrid(rows, cols);
                    }
                }
            };

            var alignRowButton = new Button { Text = "Op rij zetten", Width = 100, Height = 30 };
            alignRowButton.Click += (_, _) => designerCanvas.AlignAsRow();

            var alignColButton = new Button { Text = "Op kolom zetten", Width = 110, Height = 30 };
            alignColButton.Click += (_, _) => designerCanvas.AlignAsColumn();

            var clearAllButton = new Button { Text = "Alles wissen", Width = 100, Height = 30 };
            clearAllButton.Click += (_, _) =>
            {
                if (MessageBox.Show("Alle zones verwijderen?", "Bevestigen", MessageBoxButtons.YesNo) == DialogResult.Yes)
                {
                    ZoneConfig.Zones.Clear();
                    ZoneConfig.Save();
                    designerCanvas.Invalidate();
                }
            };
            toolbar.Controls.Add(addZoneButton);
            toolbar.Controls.Add(gridButton);
            toolbar.Controls.Add(alignRowButton);
            toolbar.Controls.Add(alignColButton);
            toolbar.Controls.Add(clearAllButton);

            _editView.Controls.Add(designerCanvas);
            _editView.Controls.Add(toolbar);
            _editView.Controls.Add(palette);
            _editView.Controls.Add(hint);
        }

        private void BuildLiveView()
        {
            _liveView = new Panel { Dock = DockStyle.Fill, Visible = false };

            _status = new Label
            {
                Dock = DockStyle.Top,
                Height = 36,
                Text = "Wachtend op touchpad-input...",
                Font = new Font("Segoe UI", 10, FontStyle.Bold),
                TextAlign = ContentAlignment.MiddleLeft,
                Padding = new Padding(8, 0, 0, 0)
            };

            _durationLabel = new Label
            {
                Dock = DockStyle.Top,
                Height = 30,
                Text = "Laatste contact-duur: -",
                Font = new Font("Segoe UI", 10, FontStyle.Bold),
                TextAlign = ContentAlignment.MiddleLeft,
                Padding = new Padding(8, 0, 0, 0),
                ForeColor = Color.DimGray
            };

            _canvas = new TouchCanvas
            {
                Dock = DockStyle.Fill,
                BackColor = Color.White,
                Margin = new Padding(8)
            };

            _liveView.Controls.Add(_canvas);
            _liveView.Controls.Add(_durationLabel);
            _liveView.Controls.Add(_status);
        }

        private void BuildDebugView()
        {
            _debugView = new Panel { Dock = DockStyle.Fill, Visible = false };

            _log = new ListBox
            {
                Dock = DockStyle.Fill,
                Font = new Font("Consolas", 8)
            };

            _debugView.Controls.Add(_log);
        }

        private void BuildCreditsView()
        {
            _creditsView = new Panel { Dock = DockStyle.Fill, Visible = false };

            var text = new Label
            {
                Dock = DockStyle.Fill,
                Padding = new Padding(16),
                Font = new Font("Segoe UI", 10),
                Text =
                        "Credits & Help\n\n" +


                        "Hoe werkt het?\n\n" +
                        
                        "1. Ga naar Edit om zones aan te maken.\n" +
                        "2. Sleep toetsen uit het palet naar het trackpad-gebied.\n" +
                        "3. Plaats, verplaats en vergroot zones zoals je wilt.\n" +
                        "4. Open Live View om het systeem te gebruiken.\n" +
                        "5. Houd een vinger op het trackpad om het toetsenbord te activeren.\n" +
                        "6. Tik met een tweede vinger op een zone om de gekoppelde toets of tekst te versturen.\n" +
                        "7. Tik buiten een zone voor een normale muisklik.\n\n" +
                        

                        "Menu's\n\n" +

                        "Edit: zones maken en aanpassen.\n" +
                        "Live View: het virtuele toetsenbord gebruiken.\n" +
                        "Debugging: technische informatie en logs bekijken.\n" +
                        "Credits & Help: uitleg over het programma.\n\n" +

                        "TrackpadNumpad"            
                 };

            _creditsView.Controls.Add(text);
        }

        protected override void OnLoad(EventArgs e)
        {
            base.OnLoad(e);

            ZoneConfig.Load();

            AddLog("=== Gevonden HID-apparaten ===");
            foreach (var line in RawInputInterop.ListHidDevices())
            {
                AddLog(line);
            }
            AddLog("=== Einde lijst ===");

            if (!RawInputInterop.RegisterTouchpad(Handle))
            {
                _status.Text = "FOUT: registratie mislukt.";
                AddLog("RegisterTouchpad is mislukt.");
            }
            else
            {
                _status.Text = "Geregistreerd. Tik licht en kort op je trackpad...";
            }
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == RawInputInterop.WM_INPUT)
            {
                HandleRawInput(m.LParam);
            }
            base.WndProc(ref m);
        }

        private void AddLog(string line)
        {
            _log.Items.Insert(0, $"[{DateTime.Now:HH:mm:ss.fff}] {line}");
            if (_log.Items.Count > 300) _log.Items.RemoveAt(_log.Items.Count - 1);
        }

        private void CleanupStaleContacts()
        {
            var now = DateTime.UtcNow;
            foreach (var id in _activeContacts.Keys.ToList())
            {
                if ((now - _activeContacts[id].StartTime).TotalMilliseconds > 600)
                {
                    _activeContacts.Remove(id);
                    AddLog($"Contact {id} geforceerd opgeruimd (vastgelopen na gemiste UP)");
                }
            }
        }

        private void HandleRawInput(IntPtr lParam)
        {
            var report = RawInputInterop.ParseTouchpadReport(lParam);
            if (report == null) return;

            if (report.LogicalMaxX > 0) _logicalMaxX = report.LogicalMaxX;
            if (report.LogicalMaxY > 0) _logicalMaxY = report.LogicalMaxY;

            var seenIds = new HashSet<int>(report.Contacts.Select(c => c.ContactId));

            // Live stippen tonen zolang een vinger op het pad staat, kleur o.b.v. hoe lang al vastgehouden.
            if (_logicalMaxX > 0 && _logicalMaxY > 0)
            {
                var livePoints = report.Contacts
                    .Select(c =>
                    {
                        double elapsed = _activeContacts.TryGetValue(c.ContactId, out var st)
                            ? (DateTime.UtcNow - st.StartTime).TotalMilliseconds
                            : 0;
                        return (pos: new PointF((float)c.X / _logicalMaxX, (float)c.Y / _logicalMaxY), elapsedMs: elapsed);
                    })
                    .ToList();
                _canvas.SetLivePoints(livePoints, TapMaxDurationMs);
            }

            foreach (var contact in report.Contacts)
            {
                if (!_activeContacts.ContainsKey(contact.ContactId))
                {
                    _activeContacts[contact.ContactId] = new ContactState
                    {
                        StartTime = DateTime.UtcNow,
                        StartX = contact.X,
                        StartY = contact.Y,
                        LastX = contact.X,
                        LastY = contact.Y
                    };
                    AddLog($"Contact {contact.ContactId} DOWN x={contact.X} y={contact.Y}");
                }
                else
                {
                    // Bijhouden waar het contact NU is, om straks (bij loslaten) te kunnen zien
                    // of het een swipe was (veel beweging) of een tik (bleef ongeveer op zijn plek).
                    var st = _activeContacts[contact.ContactId];
                    st.LastX = contact.X;
                    st.LastY = contact.Y;
                }
            }

            foreach (var id in _activeContacts.Keys.ToList())
            {
                if (seenIds.Contains(id)) continue;

                var state = _activeContacts[id];
                _activeContacts.Remove(id);
                _canvas.SetLivePoints(new List<(PointF, double)>(), TapMaxDurationMs);

                var duration = (DateTime.UtcNow - state.StartTime).TotalMilliseconds;
                double dx = state.LastX - state.StartX;
                double dy = state.LastY - state.StartY;
                double movement = Math.Sqrt(dx * dx + dy * dy);

                AddLog($"Contact {id} UP   duur={duration:F0}ms beweging={movement:F0}");

                bool isTap = duration <= TapMaxDurationMs && movement <= TapMaxMovement;
                _durationLabel.Text = $"Duur: {duration:F0}ms, beweging: {movement:F0} - {(isTap ? "TIK" : "SWIPE, genegeerd")}";
                _durationLabel.ForeColor = isTap ? Color.SeaGreen : Color.DimGray;

                if (!isTap) continue;
                if (_logicalMaxX <= 0 || _logicalMaxY <= 0) continue;

                var label = ZoneMapper.ResolveLabel(state.StartX, state.StartY, _logicalMaxX, _logicalMaxY);
                float nx = (float)state.StartX / _logicalMaxX;
                float ny = (float)state.StartY / _logicalMaxY;

                if (label != null)
                {
                    _canvas.ShowTap(nx, ny, label);
                    AddLog($"  -> TAP, label '{label}'");
                    _status.Text = $"Laatste tap: '{label}'";
                    KeyInjector.SendLabel(label);
                }
                else
                {
                    // Buiten elke zone: ouderwets muisveld - gewoon een normale klik.
                    _canvas.ShowTap(nx, ny, "🖱");
                    AddLog("  -> TAP buiten zone, muisklik verstuurd");
                    _status.Text = "Laatste tap: muisklik (muisveld)";
                    KeyInjector.SendLeftClick();
                }
            }
        }
    }

    // Tekent de trackpad-oppervlakte als 3x3 grid en toont live/laatste aanraakposities.
    internal class TouchCanvas : Panel
    {
        private List<(PointF pos, double elapsedMs)> _livePoints = new();
        private int _tapThresholdMs = 350;
        private PointF? _lastTapPoint;
        private string? _lastTapLabel;
        private readonly System.Windows.Forms.Timer _fadeTimer;

        public TouchCanvas()
        {
            DoubleBuffered = true;
            _fadeTimer = new System.Windows.Forms.Timer { Interval = 1500 };
            _fadeTimer.Tick += (_, _) =>
            {
                _lastTapPoint = null;
                _fadeTimer.Stop();
                Invalidate();
            };
        }

        public void SetLivePoints(List<(PointF pos, double elapsedMs)> points, int tapThresholdMs)
        {
            _livePoints = points;
            _tapThresholdMs = tapThresholdMs;
            Invalidate();
        }

        public void ShowTap(float nx, float ny, string label)
        {
            _lastTapPoint = new PointF(nx, ny);
            _lastTapLabel = label;
            Invalidate();
            _fadeTimer.Stop();
            _fadeTimer.Start();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            var g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;

            var padRect = new RectangleF(10, 10, Width - 20, Height - 20);

            using var borderPen = new Pen(Color.Gray, 2);
            g.DrawRectangle(borderPen, Rectangle.Round(padRect));

            using var zoneFont = new Font("Segoe UI", 16, FontStyle.Bold);
            using var zoneBrush = new SolidBrush(Color.Gainsboro);
            using var zonePen = new Pen(Color.LightGray, 1);
            foreach (var zone in ZoneConfig.Zones)
            {
                var zoneRect = new RectangleF(
                    padRect.X + zone.X * padRect.Width,
                    padRect.Y + zone.Y * padRect.Height,
                    zone.W * padRect.Width,
                    zone.H * padRect.Height);

                g.DrawRectangle(zonePen, Rectangle.Round(zoneRect));

                var text = zone.Label ?? "";
                var size = g.MeasureString(text, zoneFont);
                g.DrawString(text, zoneFont, zoneBrush,
                    zoneRect.X + (zoneRect.Width - size.Width) / 2,
                    zoneRect.Y + (zoneRect.Height - size.Height) / 2);
            }

            // Live aanraakpunten (vinger nog op het pad) - kleur toont of dit (nog) als tik zou tellen.
            foreach (var (p, elapsedMs) in _livePoints)
            {
                float px = padRect.X + p.X * padRect.Width;
                float py = padRect.Y + p.Y * padRect.Height;

                Color dotColor;
                if (elapsedMs <= _tapThresholdMs * 0.6)
                    dotColor = Color.DodgerBlue;
                else if (elapsedMs <= _tapThresholdMs)
                    dotColor = Color.Orange;
                else
                    dotColor = Color.Firebrick;

                using var liveBrush = new SolidBrush(Color.FromArgb(190, dotColor));
                g.FillEllipse(liveBrush, px - 16, py - 16, 32, 32);

                // Directe zone-bevestiging: wat zit hieronder, ongeacht tik-duur.
                var liveDigitText = ZoneConfig.Zones.FirstOrDefault(z => z.Contains(p.X, p.Y))?.Label ?? "";
                using var liveDigitFont = new Font("Segoe UI", 13, FontStyle.Bold);
                using var liveDigitBrush = new SolidBrush(Color.White);
                var liveDigitSize = g.MeasureString(liveDigitText, liveDigitFont);
                g.DrawString(liveDigitText, liveDigitFont, liveDigitBrush,
                    px - liveDigitSize.Width / 2, py - liveDigitSize.Height / 2);
            }

            // Laatste herkende tik.
            if (_lastTapPoint.HasValue)
            {
                float px = padRect.X + _lastTapPoint.Value.X * padRect.Width;
                float py = padRect.Y + _lastTapPoint.Value.Y * padRect.Height;

                using var tapBrush = new SolidBrush(Color.FromArgb(200, Color.MediumSeaGreen));
                g.FillEllipse(tapBrush, px - 16, py - 16, 32, 32);

                using var labelFont = new Font("Segoe UI", 12, FontStyle.Bold);
                using var labelBrush = new SolidBrush(Color.White);
                var text = _lastTapLabel ?? "";
                var size = g.MeasureString(text, labelFont);
                g.DrawString(text, labelFont, labelBrush, px - size.Width / 2, py - size.Height / 2);
            }
        }
    }

    // Welk teken/toets bij welke zone hoort, opgeslagen naast de .exe zodat je het zelf kan aanpassen.
    // Eén vrij te plaatsen/verslepen/vergroten zone op het trackpad. Coördinaten en afmetingen
    // zijn genormaliseerd (0.0-1.0) t.o.v. het trackpad-oppervlak, zodat het onafhankelijk is
    // van de exacte HID-resolutie van jouw specifieke laptop.
    internal class Zone
    {
        public float X { get; set; }
        public float Y { get; set; }
        public float W { get; set; }
        public float H { get; set; }
        public string Label { get; set; } = "";

        public bool Contains(float nx, float ny) =>
            nx >= X && nx <= X + W && ny >= Y && ny <= Y + H;
    }

    internal static class ZoneConfig
    {
        private static readonly string FilePath = System.IO.Path.Combine(AppContext.BaseDirectory, "zones.json");
        public const float MinSize = 0.06f;

        public static List<Zone> Zones = new()
        {
            new Zone { X = 0.02f, Y = 0.02f, W = 0.30f, H = 0.30f, Label = "1" },
            new Zone { X = 0.35f, Y = 0.02f, W = 0.30f, H = 0.30f, Label = "2" },
            new Zone { X = 0.68f, Y = 0.02f, W = 0.30f, H = 0.30f, Label = "3" },
            new Zone { X = 0.02f, Y = 0.35f, W = 0.30f, H = 0.30f, Label = "4" },
            new Zone { X = 0.35f, Y = 0.35f, W = 0.30f, H = 0.30f, Label = "5" },
            new Zone { X = 0.68f, Y = 0.35f, W = 0.30f, H = 0.30f, Label = "6" },
        };

        public static void Load()
        {
            try
            {
                if (!System.IO.File.Exists(FilePath)) return;
                var json = System.IO.File.ReadAllText(FilePath);
                var loaded = System.Text.Json.JsonSerializer.Deserialize<List<Zone>>(json);
                if (loaded != null) Zones = loaded;
            }
            catch { /* corrupt bestand negeren, standaardindeling blijft staan */ }
        }

        public static void Save()
        {
            var json = System.Text.Json.JsonSerializer.Serialize(Zones);
            System.IO.File.WriteAllText(FilePath, json);
        }
    }

    // Groot canvas dat de trackpad-vorm toont; accepteert gesleepte labels uit de palette.
    internal class ZoneDesignerCanvas : Panel
    {
        private const float HandleSize = 9f; // in pixels

        private Zone? _selectedZone;
        private enum DragMode { None, Move, ResizeTL, ResizeTR, ResizeBL, ResizeBR, ResizeT, ResizeB, ResizeL, ResizeR }
        private DragMode _dragMode = DragMode.None;
        private PointF _dragStartMouseNorm;
        private Zone? _dragStartZoneCopy;
        private RectangleF? _drawingRect; // pixel-coördinaten, tijdens het tekenen van een nieuwe zone

        public ZoneDesignerCanvas()
        {
            DoubleBuffered = true;
            AllowDrop = true;
            DragEnter += (_, e) => { if (e.Data!.GetDataPresent(DataFormats.Text)) e.Effect = DragDropEffects.Copy; };
            DragDrop += OnDragDrop;
            MouseDown += OnMouseDown;
            MouseMove += OnMouseMove;
            MouseUp += OnMouseUp;
        }

        private RectangleF PadRect => new(10, 10, Width - 20, Height - 20);

        private PointF ToNormalized(Point pt)
        {
            var pad = PadRect;
            return new PointF((pt.X - pad.X) / pad.Width, (pt.Y - pad.Y) / pad.Height);
        }

        private RectangleF ZoneToPixels(Zone z)
        {
            var pad = PadRect;
            return new RectangleF(pad.X + z.X * pad.Width, pad.Y + z.Y * pad.Height, z.W * pad.Width, z.H * pad.Height);
        }

        private Zone? ZoneAt(PointF norm) => ZoneConfig.Zones.FirstOrDefault(z => z.Contains(norm.X, norm.Y));

        // Voegt een nieuwe zone toe op een plek die nog zo leeg mogelijk is, zodat dit altijd werkt
        // ook als het canvas al aardig vol staat met bestaande zones.
        public void AddNewZoneAuto()
        {
            const float size = 0.20f;
            var candidates = new List<PointF>();
            for (float y = 0.02f; y <= 1 - size; y += 0.08f)
                for (float x = 0.02f; x <= 1 - size; x += 0.08f)
                    candidates.Add(new PointF(x, y));

            var best = candidates
                .OrderBy(c => ZoneConfig.Zones.Count(z => z.Contains(c.X + size / 2, c.Y + size / 2)))
                .ThenBy(c => c.Y).ThenBy(c => c.X)
                .First();

            var zone = new Zone { X = best.X, Y = best.Y, W = size, H = size, Label = "" };
            ZoneConfig.Zones.Add(zone);
            _selectedZone = zone;
            ZoneConfig.Save();
            Invalidate();
        }

        // Vervangt alle zones door een net rooster van rows x cols, genummerd 1, 2, 3... van
        // linksboven naar rechtsonder (zelfde volgorde als de oorspronkelijke numpad-indeling).
        public void GenerateGrid(int rows, int cols)
        {
            const float margin = 0.02f;
            const float gap = 0.015f;
            float totalW = 1 - 2 * margin - gap * (cols - 1);
            float totalH = 1 - 2 * margin - gap * (rows - 1);
            float cellW = totalW / cols;
            float cellH = totalH / rows;

            ZoneConfig.Zones.Clear();
            int n = 1;
            for (int row = 0; row < rows; row++)
            {
                for (int col = 0; col < cols; col++)
                {
                    ZoneConfig.Zones.Add(new Zone
                    {
                        X = margin + col * (cellW + gap),
                        Y = margin + row * (cellH + gap),
                        W = cellW,
                        H = cellH,
                        Label = n.ToString()
                    });
                    n++;
                }
            }
            _selectedZone = null;
            ZoneConfig.Save();
            Invalidate();
        }

        // Zet alle bestaande zones (in hun huidige linker-naar-rechts volgorde) netjes op
        // één rij, gelijk verdeeld en even groot.
        public void AlignAsRow()
        {
            var zones = ZoneConfig.Zones.OrderBy(z => z.X).ToList();
            if (zones.Count == 0) return;

            const float margin = 0.02f, gap = 0.015f, y = 0.35f, h = 0.30f;
            float w = (1 - 2 * margin - gap * (zones.Count - 1)) / zones.Count;
            for (int i = 0; i < zones.Count; i++)
            {
                zones[i].X = margin + i * (w + gap);
                zones[i].Y = y;
                zones[i].W = w;
                zones[i].H = h;
            }
            ZoneConfig.Save();
            Invalidate();
        }

        // Zelfde, maar dan verticaal (van boven naar onder) i.p.v. horizontaal.
        public void AlignAsColumn()
        {
            var zones = ZoneConfig.Zones.OrderBy(z => z.Y).ToList();
            if (zones.Count == 0) return;

            const float margin = 0.02f, gap = 0.015f, x = 0.35f, w = 0.30f;
            float h = (1 - 2 * margin - gap * (zones.Count - 1)) / zones.Count;
            for (int i = 0; i < zones.Count; i++)
            {
                zones[i].Y = margin + i * (h + gap);
                zones[i].X = x;
                zones[i].W = w;
                zones[i].H = h;
            }
            ZoneConfig.Save();
            Invalidate();
        }

        // Welk handvat van de geselecteerde zone (indien aanwezig) wordt geraakt: 4 hoeken + 4 zijkanten,
        // zoals de resize-vierkantjes die je kent van Word/afbeeldingen.
        private DragMode HandleAt(Point pt)
        {
            if (_selectedZone == null) return DragMode.None;
            var r = ZoneToPixels(_selectedZone);
            float midX = r.Left + r.Width / 2, midY = r.Top + r.Height / 2;
            var handles = new (DragMode mode, PointF pos)[]
            {
                (DragMode.ResizeTL, new PointF(r.Left, r.Top)),
                (DragMode.ResizeTR, new PointF(r.Right, r.Top)),
                (DragMode.ResizeBL, new PointF(r.Left, r.Bottom)),
                (DragMode.ResizeBR, new PointF(r.Right, r.Bottom)),
                (DragMode.ResizeT, new PointF(midX, r.Top)),
                (DragMode.ResizeB, new PointF(midX, r.Bottom)),
                (DragMode.ResizeL, new PointF(r.Left, midY)),
                (DragMode.ResizeR, new PointF(r.Right, midY)),
            };
            foreach (var (mode, pos) in handles)
            {
                if (Math.Abs(pt.X - pos.X) <= HandleSize && Math.Abs(pt.Y - pos.Y) <= HandleSize)
                    return mode;
            }
            return DragMode.None;
        }

        private void OnDragDrop(object? sender, DragEventArgs e)
        {
            if (!e.Data!.GetDataPresent(DataFormats.Text)) return;
            var text = (string)e.Data.GetData(DataFormats.Text)!;
            var pt = PointToClient(new Point(e.X, e.Y));
            var norm = ToNormalized(pt);

            var zone = ZoneAt(norm);
            if (zone != null)
            {
                zone.Label = text; // bestaande zone: alleen het label bijwerken
            }
            else
            {
                // Geen zone hier: nieuwe zone aanmaken op de plek waar losgelaten is.
                const float defaultSize = 0.20f;
                zone = new Zone
                {
                    X = Math.Clamp(norm.X - defaultSize / 2, 0, 1 - defaultSize),
                    Y = Math.Clamp(norm.Y - defaultSize / 2, 0, 1 - defaultSize),
                    W = defaultSize,
                    H = defaultSize,
                    Label = text
                };
                ZoneConfig.Zones.Add(zone);
            }

            _selectedZone = zone;
            ZoneConfig.Save();
            Invalidate();
        }

        private void OnMouseDown(object? sender, MouseEventArgs e)
        {
            if (e.Button == MouseButtons.Right)
            {
                var norm = ToNormalized(e.Location);
                var zone = ZoneAt(norm);
                if (zone != null)
                {
                    ZoneConfig.Zones.Remove(zone);
                    if (_selectedZone == zone) _selectedZone = null;
                    ZoneConfig.Save();
                    Invalidate();
                }
                return;
            }

            if (e.Button != MouseButtons.Left) return;

            var handle = HandleAt(e.Location);
            if (handle != DragMode.None)
            {
                _dragMode = handle;
                _dragStartMouseNorm = ToNormalized(e.Location);
                _dragStartZoneCopy = new Zone { X = _selectedZone!.X, Y = _selectedZone.Y, W = _selectedZone.W, H = _selectedZone.H, Label = _selectedZone.Label };
                return;
            }

            var normPt = ToNormalized(e.Location);
            var hitZone = ZoneAt(normPt);
            if (hitZone != null)
            {
                _selectedZone = hitZone;
                _dragMode = DragMode.Move;
                _dragStartMouseNorm = normPt;
                _dragStartZoneCopy = new Zone { X = hitZone.X, Y = hitZone.Y, W = hitZone.W, H = hitZone.H, Label = hitZone.Label };
            }
            else
            {
                // Lege plek: begin een nieuwe zone te tekenen (Paint-stijl rechthoek).
                _selectedZone = null;
                _drawingRect = new RectangleF(e.Location, Size.Empty);
            }
            Invalidate();
        }

        private void OnMouseMove(object? sender, MouseEventArgs e)
        {
            if (_drawingRect.HasValue)
            {
                var start = _drawingRect.Value.Location;
                var x = Math.Min(start.X, e.X);
                var y = Math.Min(start.Y, e.Y);
                var w = Math.Abs(e.X - start.X);
                var h = Math.Abs(e.Y - start.Y);
                _drawingRect = new RectangleF(x, y, w, h);
                Invalidate();
                return;
            }

            if (_dragMode == DragMode.None)
            {
                // Niet aan het slepen: cursor alvast tonen wat een klik hier zou doen.
                var handleHere = HandleAt(e.Location);
                Cursor = handleHere switch
                {
                    DragMode.ResizeTL or DragMode.ResizeBR => Cursors.SizeNWSE,
                    DragMode.ResizeTR or DragMode.ResizeBL => Cursors.SizeNESW,
                    DragMode.ResizeT or DragMode.ResizeB => Cursors.SizeNS,
                    DragMode.ResizeL or DragMode.ResizeR => Cursors.SizeWE,
                    _ => ZoneAt(ToNormalized(e.Location)) != null ? Cursors.SizeAll : Cursors.Cross
                };
                return;
            }

            if (_selectedZone == null || _dragStartZoneCopy == null) return;

            var norm = ToNormalized(e.Location);
            float dx = norm.X - _dragStartMouseNorm.X;
            float dy = norm.Y - _dragStartMouseNorm.Y;
            var orig = _dragStartZoneCopy;

            switch (_dragMode)
            {
                case DragMode.Move:
                    _selectedZone.X = Math.Clamp(orig.X + dx, 0, 1 - orig.W);
                    _selectedZone.Y = Math.Clamp(orig.Y + dy, 0, 1 - orig.H);
                    break;
                case DragMode.ResizeBR:
                    _selectedZone.W = Math.Clamp(orig.W + dx, ZoneConfig.MinSize, 1 - orig.X);
                    _selectedZone.H = Math.Clamp(orig.H + dy, ZoneConfig.MinSize, 1 - orig.Y);
                    break;
                case DragMode.ResizeTL:
                    float newX = Math.Clamp(orig.X + dx, 0, orig.X + orig.W - ZoneConfig.MinSize);
                    float newY = Math.Clamp(orig.Y + dy, 0, orig.Y + orig.H - ZoneConfig.MinSize);
                    _selectedZone.W = orig.X + orig.W - newX;
                    _selectedZone.H = orig.Y + orig.H - newY;
                    _selectedZone.X = newX;
                    _selectedZone.Y = newY;
                    break;
                case DragMode.ResizeTR:
                    float newY2 = Math.Clamp(orig.Y + dy, 0, orig.Y + orig.H - ZoneConfig.MinSize);
                    _selectedZone.H = orig.Y + orig.H - newY2;
                    _selectedZone.Y = newY2;
                    _selectedZone.W = Math.Clamp(orig.W + dx, ZoneConfig.MinSize, 1 - orig.X);
                    break;
                case DragMode.ResizeBL:
                    float newX2 = Math.Clamp(orig.X + dx, 0, orig.X + orig.W - ZoneConfig.MinSize);
                    _selectedZone.W = orig.X + orig.W - newX2;
                    _selectedZone.X = newX2;
                    _selectedZone.H = Math.Clamp(orig.H + dy, ZoneConfig.MinSize, 1 - orig.Y);
                    break;
                case DragMode.ResizeT:
                    float newY3 = Math.Clamp(orig.Y + dy, 0, orig.Y + orig.H - ZoneConfig.MinSize);
                    _selectedZone.H = orig.Y + orig.H - newY3;
                    _selectedZone.Y = newY3;
                    break;
                case DragMode.ResizeB:
                    _selectedZone.H = Math.Clamp(orig.H + dy, ZoneConfig.MinSize, 1 - orig.Y);
                    break;
                case DragMode.ResizeL:
                    float newX3 = Math.Clamp(orig.X + dx, 0, orig.X + orig.W - ZoneConfig.MinSize);
                    _selectedZone.W = orig.X + orig.W - newX3;
                    _selectedZone.X = newX3;
                    break;
                case DragMode.ResizeR:
                    _selectedZone.W = Math.Clamp(orig.W + dx, ZoneConfig.MinSize, 1 - orig.X);
                    break;
            }
            Invalidate();
        }

        private void OnMouseUp(object? sender, MouseEventArgs e)
        {
            if (_drawingRect.HasValue)
            {
                var rectPx = _drawingRect.Value;
                _drawingRect = null;

                if (rectPx.Width > 15 && rectPx.Height > 15)
                {
                    var pad = PadRect;
                    var zone = new Zone
                    {
                        X = Math.Clamp((rectPx.X - pad.X) / pad.Width, 0, 1),
                        Y = Math.Clamp((rectPx.Y - pad.Y) / pad.Height, 0, 1),
                        W = Math.Max(rectPx.Width / pad.Width, ZoneConfig.MinSize),
                        H = Math.Max(rectPx.Height / pad.Height, ZoneConfig.MinSize),
                        Label = ""
                    };
                    ZoneConfig.Zones.Add(zone);
                    _selectedZone = zone;
                    ZoneConfig.Save();
                }
                Invalidate();
                return;
            }

            if (_dragMode != DragMode.None)
            {
                _dragMode = DragMode.None;
                _dragStartZoneCopy = null;
                ZoneConfig.Save();
                Invalidate();
            }
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            var g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;

            var padRect = PadRect;
            using var borderPen = new Pen(Color.Gray, 2);
            g.DrawRectangle(borderPen, Rectangle.Round(padRect));

            using var font = new Font("Segoe UI", 16, FontStyle.Bold);
            using var brush = new SolidBrush(Color.DimGray);

            foreach (var zone in ZoneConfig.Zones)
            {
                var r = ZoneToPixels(zone);
                bool selected = zone == _selectedZone;

                using var fillBrush = new SolidBrush(Color.FromArgb(selected ? 40 : 15, Color.DodgerBlue));
                g.FillRectangle(fillBrush, r);

                using var zonePen = new Pen(selected ? Color.DodgerBlue : Color.Gray, selected ? 2 : 1);
                g.DrawRectangle(zonePen, Rectangle.Round(r));

                var text = zone.Label ?? "";
                var size = g.MeasureString(text, font);
                g.DrawString(text, font, brush, r.X + (r.Width - size.Width) / 2, r.Y + (r.Height - size.Height) / 2);

                if (selected)
                {
                    float midX = r.Left + r.Width / 2, midY = r.Top + r.Height / 2;
                    var handlePositions = new[]
                    {
                        new PointF(r.Left, r.Top), new PointF(r.Right, r.Top),
                        new PointF(r.Left, r.Bottom), new PointF(r.Right, r.Bottom),
                        new PointF(midX, r.Top), new PointF(midX, r.Bottom),
                        new PointF(r.Left, midY), new PointF(r.Right, midY),
                    };
                    using var handleFill = new SolidBrush(Color.White);
                    using var handleBorder = new Pen(Color.DodgerBlue, 1.5f);
                    foreach (var pos in handlePositions)
                    {
                        var rect = new RectangleF(pos.X - HandleSize / 2, pos.Y - HandleSize / 2, HandleSize, HandleSize);
                        g.FillRectangle(handleFill, rect);
                        g.DrawRectangle(handleBorder, Rectangle.Round(rect));
                    }
                }
            }

            if (_drawingRect.HasValue)
            {
                using var previewPen = new Pen(Color.DodgerBlue, 2) { DashStyle = DashStyle.Dash };
                g.DrawRectangle(previewPen, Rectangle.Round(_drawingRect.Value));
            }
        }
    }

    // Zoekt de zone waar het punt in valt. Null = geen zone daar -> telt als "muisveld".
    internal static class ZoneMapper
    {
        public static string? ResolveLabel(int x, int y, int maxX, int maxY)
        {
            float nx = (float)x / maxX;
            float ny = (float)y / maxY;

            foreach (var zone in ZoneConfig.Zones)
            {
                if (zone.Contains(nx, ny))
                    return string.IsNullOrEmpty(zone.Label) ? null : zone.Label;
            }
            return null;
        }
    }

    internal static class KeyInjector
    {
        private static readonly Dictionary<string, ushort> NamedKeys = new(StringComparer.OrdinalIgnoreCase)
        {
            { "enter", 0x0D }, { "backspace", 0x08 }, { "tab", 0x09 }, { "space", 0x20 },
            { "left", 0x25 }, { "up", 0x26 }, { "right", 0x27 }, { "down", 0x28 },
            { "delete", 0x2E }, { "escape", 0x1B }
        };

        // Stuurt een heel label: een genoemde toets (Enter/Backspace/...), of losse tekens
        // (cijfers, letters, symbolen zoals + - * /) via VkKeyScan zodat ook Shift meegenomen wordt.
        public static void SendLabel(string label)
        {
            if (NamedKeys.TryGetValue(label, out var namedVk))
            {
                SendVirtualKey(namedVk, shift: false);
                return;
            }

            foreach (var ch in label)
            {
                short scan = NativeInput.VkKeyScan(ch);
                if (scan == -1) continue;
                ushort vk = (ushort)(scan & 0xFF);
                bool shift = (scan & 0x100) != 0;
                SendVirtualKey(vk, shift);
            }
        }

        private static void SendVirtualKey(ushort vk, bool shift)
        {
            var inputs = new List<NativeInput.INPUT>();
            if (shift) inputs.Add(NativeInput.KeyDown(0x10)); // VK_SHIFT
            inputs.Add(NativeInput.KeyDown(vk));
            inputs.Add(NativeInput.KeyUp(vk));
            if (shift) inputs.Add(NativeInput.KeyUp(0x10));

            var arr = inputs.ToArray();
            NativeInput.SendInput((uint)arr.Length, arr, Marshal.SizeOf<NativeInput.INPUT>());
        }

        // Voor tikken buiten elke zone: gewoon een normale linkermuisklik, alsof tap-to-click
        // daar nog gewoon aanstond ("ouderwets muisveld").
        public static void SendLeftClick()
        {
            var arr = new[]
            {
                NativeInput.MouseButton(NativeInput.MOUSEEVENTF_LEFTDOWN),
                NativeInput.MouseButton(NativeInput.MOUSEEVENTF_LEFTUP)
            };
            NativeInput.SendInput((uint)arr.Length, arr, Marshal.SizeOf<NativeInput.INPUT>());
        }
    }

    internal static class NativeInput
    {
        [StructLayout(LayoutKind.Sequential)]
        public struct INPUT
        {
            public uint type;
            public InputUnion U;
        }

        [StructLayout(LayoutKind.Explicit, Size = 32)]
        public struct InputUnion
        {
            [FieldOffset(0)] public KEYBDINPUT ki;
            [FieldOffset(0)] public MOUSEINPUT mi;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct KEYBDINPUT
        {
            public ushort wVk;
            public ushort wScan;
            public uint dwFlags;
            public uint time;
            public IntPtr dwExtraInfo;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct MOUSEINPUT
        {
            public int dx;
            public int dy;
            public uint mouseData;
            public uint dwFlags;
            public uint time;
            public IntPtr dwExtraInfo;
        }

        private const uint INPUT_MOUSE = 0;
        private const uint INPUT_KEYBOARD = 1;
        private const uint KEYEVENTF_KEYUP = 0x0002;
        public const uint MOUSEEVENTF_LEFTDOWN = 0x0002;
        public const uint MOUSEEVENTF_LEFTUP = 0x0004;

        public static INPUT KeyDown(ushort vk) => new()
        {
            type = INPUT_KEYBOARD,
            U = new InputUnion { ki = new KEYBDINPUT { wVk = vk } }
        };

        public static INPUT KeyUp(ushort vk) => new()
        {
            type = INPUT_KEYBOARD,
            U = new InputUnion { ki = new KEYBDINPUT { wVk = vk, dwFlags = KEYEVENTF_KEYUP } }
        };

        public static INPUT MouseButton(uint flags) => new()
        {
            type = INPUT_MOUSE,
            U = new InputUnion { mi = new MOUSEINPUT { dwFlags = flags } }
        };

        [DllImport("user32.dll", SetLastError = true)]
        public static extern uint SendInput(uint nInputs, INPUT[] pInputs, int cbSize);

        [DllImport("user32.dll")]
        public static extern short VkKeyScan(char ch);
    }

    // Rauwe HID-interop met de precision touchpad.
    internal static class RawInputInterop
    {
        public const int WM_INPUT = 0x00FF;
        private const uint RIDEV_INPUTSINK = 0x00000100;
        private const uint RID_INPUT = 0x10000003;
        private const uint RIDI_PREPARSEDDATA = 0x20000005;
        private const uint HIDP_STATUS_SUCCESS = 0x00110000;

        public class TouchpadReport
        {
            public List<Contact> Contacts { get; } = new();
            public int LogicalMaxX;
            public int LogicalMaxY;
        }

        public class Contact
        {
            public int ContactId;
            public int X;
            public int Y;
        }

        public static bool RegisterTouchpad(IntPtr windowHandle)
        {
            var devices = new[]
            {
                new RAWINPUTDEVICE
                {
                    usUsagePage = 0x000D,
                    usUsage = 0x0005,
                    dwFlags = RIDEV_INPUTSINK,
                    hwndTarget = windowHandle
                },
                new RAWINPUTDEVICE
                {
                    usUsagePage = 0x000D,
                    usUsage = 0x0004,
                    dwFlags = RIDEV_INPUTSINK,
                    hwndTarget = windowHandle
                }
            };
            return RegisterRawInputDevices(devices, (uint)devices.Length, (uint)Marshal.SizeOf<RAWINPUTDEVICE>());
        }

        public static List<string> ListHidDevices()
        {
            var result = new List<string>();

            uint count = 0;
            uint itemSize = (uint)Marshal.SizeOf<RAWINPUTDEVICELIST>();
            GetRawInputDeviceList(null, ref count, itemSize);
            if (count == 0)
            {
                result.Add("(geen HID-apparaten gevonden)");
                return result;
            }

            var list = new RAWINPUTDEVICELIST[count];
            GetRawInputDeviceList(list, ref count, itemSize);

            foreach (var entry in list)
            {
                if (entry.dwType != RIM_TYPEHID) continue;

                uint infoSize = (uint)Marshal.SizeOf<RID_DEVICE_INFO>();
                var info = new RID_DEVICE_INFO { cbSize = infoSize };
                IntPtr infoPtr = Marshal.AllocHGlobal((int)infoSize);
                try
                {
                    Marshal.StructureToPtr(info, infoPtr, false);
                    if (GetRawInputDeviceInfo(entry.hDevice, RIDI_DEVICEINFO, infoPtr, ref infoSize) > 0)
                    {
                        var filled = Marshal.PtrToStructure<RID_DEVICE_INFO>(infoPtr);
                        result.Add($"HID device: usagePage=0x{filled.usUsagePage:X2} usage=0x{filled.usUsage:X2} vendor=0x{filled.dwVendorId:X4} product=0x{filled.dwProductId:X4}");
                    }
                }
                finally
                {
                    Marshal.FreeHGlobal(infoPtr);
                }
            }

            if (result.Count == 0) result.Add("(geen HID-type devices)");
            return result;
        }

        public static TouchpadReport? ParseTouchpadReport(IntPtr lParam)
        {
            uint rawSize = 0;
            uint headerSize = (uint)Marshal.SizeOf<RAWINPUTHEADER>();

            if (GetRawInputData(lParam, RID_INPUT, IntPtr.Zero, ref rawSize, headerSize) != 0)
                return null;

            IntPtr rawBuffer = Marshal.AllocHGlobal((int)rawSize);
            IntPtr preparsedData = IntPtr.Zero;
            IntPtr hidDataPtr = IntPtr.Zero;

            try
            {
                if (GetRawInputData(lParam, RID_INPUT, rawBuffer, ref rawSize, headerSize) != rawSize)
                    return null;

                var rawInput = Marshal.PtrToStructure<RAWINPUT>(rawBuffer);
                int hidBytesLength = (int)(rawInput.Hid.dwSizeHid * rawInput.Hid.dwCount);

                var hidBytes = new byte[Math.Max(hidBytesLength, 0)];
                if (hidBytesLength > 0)
                {
                    int offset = (int)rawSize - hidBytesLength;
                    Marshal.Copy(IntPtr.Add(rawBuffer, offset), hidBytes, 0, hidBytesLength);
                }

                // Geen HID-bytes (komt voor bij het "loslaten"-rapport op sommige drivers) -
                // dit betekent geen actieve contacten meer, niet "onbekend/negeren".
                if (hidBytesLength <= 0) return new TouchpadReport();

                hidDataPtr = Marshal.AllocHGlobal(hidBytesLength);
                Marshal.Copy(hidBytes, 0, hidDataPtr, hidBytesLength);

                uint preparsedSize = 0;
                if (GetRawInputDeviceInfo(rawInput.Header.hDevice, RIDI_PREPARSEDDATA, IntPtr.Zero, ref preparsedSize) != 0)
                    return new TouchpadReport();

                preparsedData = Marshal.AllocHGlobal((int)preparsedSize);
                if (GetRawInputDeviceInfo(rawInput.Header.hDevice, RIDI_PREPARSEDDATA, preparsedData, ref preparsedSize) != preparsedSize)
                    return new TouchpadReport();

                if (HidP_GetCaps(preparsedData, out HIDP_CAPS caps) != HIDP_STATUS_SUCCESS)
                    return new TouchpadReport();

                ushort valueCapsLength = caps.NumberInputValueCaps;
                var valueCaps = new HIDP_VALUE_CAPS[valueCapsLength];
                if (HidP_GetValueCaps(0, valueCaps, ref valueCapsLength, preparsedData) != HIDP_STATUS_SUCCESS)
                    return new TouchpadReport();

                var report = new TouchpadReport();
                uint contactCount = 0;
                int curId = -1, curX = -1, curY = -1;

                foreach (var cap in valueCaps.OrderBy(c => c.LinkCollection))
                {
                    if (HidP_GetUsageValue(0, cap.UsagePage, cap.LinkCollection, cap.Usage,
                            out uint value, preparsedData, hidDataPtr, (uint)hidBytesLength) != HIDP_STATUS_SUCCESS)
                        continue;

                    if (cap.LinkCollection == 0)
                    {
                        if (cap.UsagePage == 0x0D && cap.Usage == 0x54)
                            contactCount = value;
                        continue;
                    }

                    switch (cap.UsagePage, cap.Usage)
                    {
                        case (0x0D, 0x51):
                            curId = (int)value;
                            break;
                        case (0x01, 0x30):
                            curX = (int)value;
                            if (report.LogicalMaxX == 0) report.LogicalMaxX = cap.LogicalMax;
                            break;
                        case (0x01, 0x31):
                            curY = (int)value;
                            if (report.LogicalMaxY == 0) report.LogicalMaxY = cap.LogicalMax;
                            break;
                    }

                    if (curId >= 0 && curX >= 0 && curY >= 0)
                    {
                        report.Contacts.Add(new Contact { ContactId = curId, X = curX, Y = curY });
                        curId = curX = curY = -1;
                        if (report.Contacts.Count >= contactCount) break;
                    }
                }

                return report;
            }
            finally
            {
                Marshal.FreeHGlobal(rawBuffer);
                if (hidDataPtr != IntPtr.Zero) Marshal.FreeHGlobal(hidDataPtr);
                if (preparsedData != IntPtr.Zero) Marshal.FreeHGlobal(preparsedData);
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct RAWINPUTDEVICE
        {
            public ushort usUsagePage;
            public ushort usUsage;
            public uint dwFlags;
            public IntPtr hwndTarget;
        }

        private const uint RIM_TYPEHID = 2;
        private const uint RIDI_DEVICEINFO = 0x2000000b;

        [StructLayout(LayoutKind.Sequential)]
        private struct RAWINPUTDEVICELIST
        {
            public IntPtr hDevice;
            public uint dwType;
        }

        [StructLayout(LayoutKind.Explicit)]
        private struct RID_DEVICE_INFO
        {
            [FieldOffset(0)] public uint cbSize;
            [FieldOffset(4)] public uint dwType;
            [FieldOffset(8)] public uint dwVendorId;
            [FieldOffset(12)] public uint dwProductId;
            [FieldOffset(16)] public uint dwVersionNumber;
            [FieldOffset(20)] public ushort usUsagePage;
            [FieldOffset(22)] public ushort usUsage;
        }

        [DllImport("User32.dll", SetLastError = true)]
        private static extern uint GetRawInputDeviceList([In, Out] RAWINPUTDEVICELIST[]? pRawInputDeviceList, ref uint puiNumDevices, uint cbSize);

        [StructLayout(LayoutKind.Sequential)]
        private struct RAWINPUTHEADER
        {
            public uint dwType;
            public uint dwSize;
            public IntPtr hDevice;
            public IntPtr wParam;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct RAWHID
        {
            public uint dwSizeHid;
            public uint dwCount;
            public IntPtr bRawData;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct RAWINPUT
        {
            public RAWINPUTHEADER Header;
            public RAWHID Hid;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct HIDP_CAPS
        {
            public ushort Usage;
            public ushort UsagePage;
            public ushort InputReportByteLength;
            public ushort OutputReportByteLength;
            public ushort FeatureReportByteLength;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 17)]
            public ushort[] Reserved;
            public ushort NumberLinkCollectionNodes;
            public ushort NumberInputButtonCaps;
            public ushort NumberInputValueCaps;
            public ushort NumberInputDataIndices;
            public ushort NumberOutputButtonCaps;
            public ushort NumberOutputValueCaps;
            public ushort NumberOutputDataIndices;
            public ushort NumberFeatureButtonCaps;
            public ushort NumberFeatureValueCaps;
            public ushort NumberFeatureDataIndices;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct HIDP_VALUE_CAPS
        {
            public ushort UsagePage;
            public byte ReportID;
            [MarshalAs(UnmanagedType.U1)] public bool IsAlias;
            public ushort BitField;
            public ushort LinkCollection;
            public ushort LinkUsage;
            public ushort LinkUsagePage;
            [MarshalAs(UnmanagedType.U1)] public bool IsRange;
            [MarshalAs(UnmanagedType.U1)] public bool IsStringRange;
            [MarshalAs(UnmanagedType.U1)] public bool IsDesignatorRange;
            [MarshalAs(UnmanagedType.U1)] public bool IsAbsolute;
            [MarshalAs(UnmanagedType.U1)] public bool HasNull;
            public byte Reserved;
            public ushort BitSize;
            public ushort ReportCount;
            [MarshalAs(UnmanagedType.ByValArray, SizeConst = 5)]
            public ushort[] Reserved2;
            public uint UnitsExp;
            public uint Units;
            public int LogicalMin;
            public int LogicalMax;
            public int PhysicalMin;
            public int PhysicalMax;
            public ushort UsageMin;
            public ushort UsageMax;
            public ushort StringMin;
            public ushort StringMax;
            public ushort DesignatorMin;
            public ushort DesignatorMax;
            public ushort DataIndexMin;
            public ushort DataIndexMax;

            public ushort Usage => UsageMin;
        }

        [DllImport("User32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool RegisterRawInputDevices(RAWINPUTDEVICE[] pRawInputDevices, uint uiNumDevices, uint cbSize);

        [DllImport("User32.dll", SetLastError = true)]
        private static extern uint GetRawInputData(IntPtr hRawInput, uint uiCommand, IntPtr pData, ref uint pcbSize, uint cbSizeHeader);

        [DllImport("User32.dll", SetLastError = true)]
        private static extern uint GetRawInputDeviceInfo(IntPtr hDevice, uint uiCommand, IntPtr pData, ref uint pcbSize);

        [DllImport("Hid.dll", SetLastError = true)]
        private static extern uint HidP_GetCaps(IntPtr preparsedData, out HIDP_CAPS capabilities);

        [DllImport("Hid.dll", CharSet = CharSet.Auto)]
        private static extern uint HidP_GetValueCaps(int reportType, [Out] HIDP_VALUE_CAPS[] valueCaps, ref ushort valueCapsLength, IntPtr preparsedData);

        [DllImport("Hid.dll", CharSet = CharSet.Auto)]
        private static extern uint HidP_GetUsageValue(int reportType, ushort usagePage, ushort linkCollection, ushort usage,
            out uint usageValue, IntPtr preparsedData, IntPtr report, uint reportLength);
    }
}
