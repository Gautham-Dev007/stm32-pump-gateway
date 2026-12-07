using System;
using System.Collections.Generic;
using System.Text;
using Antmicro.Renode.Core;

namespace Antmicro.Renode.Peripherals.Miscellaneous
{
    public class ESP32Pins : IGPIOReceiver
    {
        public ESP32Pins(IMachine machine)
        {
            this.machine = machine;
            Reset();
        }

        private double Now => machine.LocalTimeSource.ElapsedVirtualTime.TotalMilliseconds;

        public void OnGPIO(int number, bool value)
        {
            var t = Now;
            if(number == 0)
            {
                Log(t, "EN=" + (value ? 1 : 0));
                if(value && !en)
                {
                    if(io0)
                    {
                        boots++;
                    }
                    else
                    {
                        download++;
                    }
                }
                en = value;
            }
            else if(number == 1)
            {
                Log(t, "IO0=" + (value ? 1 : 0));
                io0 = value;
            }
        }

        public void Reset()
        {
            // The pins are outputs of the MCU: after an MCU reset EN is low (held in reset) and IO0 high (pin map).
            en = false;
            io0 = true;
        }

        public string State => string.Format("boots={0} en={1} io0={2} download={3}", boots, en ? 1 : 0, io0 ? 1 : 0, download);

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
        }

        private void Log(double t, string text)
        {
            history.Add(string.Format(System.Globalization.CultureInfo.InvariantCulture, "t={0:F1} {1}", t, text));
        }

        private readonly IMachine machine;
        private readonly List<string> history = new List<string>();
        private bool en, io0 = true;
        private int boots, download;
    }
}
