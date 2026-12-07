using System;
using System.Collections.Generic;
using System.Text;
using Antmicro.Renode.Core;
using Antmicro.Renode.Peripherals.Analog;

namespace Antmicro.Renode.Peripherals.Miscellaneous
{
    public class PumpContactors : IGPIOReceiver
    {
        public PumpContactors(IMachine machine, STM32G0B1_ADC adc)
        {
            this.machine = machine;
            this.adc = adc;
            Reset();
        }

        public void OnGPIO(int number, bool value)
        {
            if(number < 0 || number > 2)
            {
                return;
            }
            var bit = 1 << number;
            var old = relays;
            relays = value ? relays | bit : relays & ~bit;
            if(old != relays)
            {
                var t = machine.LocalTimeSource.ElapsedVirtualTime.TotalMilliseconds;
                history.Add(string.Format(System.Globalization.CultureInfo.InvariantCulture,
                    "t={0:F1} {1}={2}", t, Names[number], value ? 1 : 0));
                if((relays & 6) == 6)
                {
                    StarDeltaOverlap = true;
                }
            }
            Update();
        }

        public void Reset()
        {
            relays = 0;
            // History, Welded and Enabled survive a machine reset on purpose (a reset of the MCU
            // does not un-weld a contactor, and the test reads the history across reboots).
            Update();
        }

        public bool Enabled
        {
            get => enabled;
            set { enabled = value; Update(); }
        }

        public bool Welded
        {
            get => welded;
            set { welded = value; Update(); }
        }

        public int Relays => relays;
        public bool StarDeltaOverlap { get; private set; }

        public string History
        {
            get
            {
                var sb = new StringBuilder();
                foreach(var h in history)
                {
                    sb.Append(h).Append('\n');
                }
                return sb.ToString();
            }
        }

        public void ClearHistory()
        {
            history.Clear();
            StarDeltaOverlap = false;
        }

        private void Update()
        {
            var flow = !enabled || welded || (relays & 1) != 0;
            foreach(var ch in CurrentChannels)
            {
                adc.SetChannelScale(ch, flow ? 1.0 : 0.0);
            }
        }

        private static readonly int[] CurrentChannels = { 5, 6, 7 };   // I_L1..I_L3 (PA5..PA7)
        private static readonly string[] Names = { "MAIN", "STAR", "DELTA" };
        private readonly IMachine machine;
        private readonly STM32G0B1_ADC adc;
        private readonly List<string> history = new List<string>();
        private int relays;
        private bool enabled;
        private bool welded;
    }
}
