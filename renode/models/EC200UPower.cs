using System;
using System.Collections.Generic;
using System.Text;
using Antmicro.Renode.Core;

namespace Antmicro.Renode.Peripherals.Miscellaneous
{
    public class EC200UPower : IGPIOReceiver
    {
        public EC200UPower(IMachine machine)
        {
            this.machine = machine;
            Status = new GPIO();
            Reset();
        }

        public GPIO Status { get; }

        private double Now => machine.LocalTimeSource.ElapsedVirtualTime.TotalMilliseconds;

        public void OnGPIO(int number, bool value)
        {
            var t = Now;
            switch(number)
            {
            case 0: // PWRKEY
                Log(t, "PWRKEY=" + (value ? 1 : 0));
                if(value && keyT0 < 0)
                {
                    keyT0 = t;
                }
                else if(!value && keyT0 >= 0)
                {
                    var held = t - keyT0;
                    keyT0 = -1;
                    if(vbat && !moduleOn && held >= 2000)
                    {
                        SetModule(true, t, string.Format("on after {0:F1} ms PWRKEY", held));
                    }
                    else if(moduleOn && held >= 3000)
                    {
                        SetModule(false, t, string.Format("off after {0:F1} ms PWRKEY", held));
                    }
                    else
                    {
                        Log(t, string.Format("PWRKEY pulse of {0:F1} ms ignored", held));
                    }
                }
                break;
            case 1: // RESET_N
                Log(t, "RESET_N=" + (value ? 1 : 0));
                if(value && resetT0 < 0)
                {
                    resetT0 = t;
                }
                else if(!value && resetT0 >= 0)
                {
                    var held = t - resetT0;
                    resetT0 = -1;
                    if(moduleOn && held >= 100)
                    {
                        Log(t, string.Format("restart after {0:F1} ms RESET_N", held));
                        restarted++;
                        boots++;
                    }
                }
                break;
            case 2: // VBAT enable
                Log(t, "VBAT=" + (value ? 1 : 0));
                vbat = value;
                if(!value && moduleOn)
                {
                    SetModule(false, t, "VBAT removed");
                }
                break;
            }
        }

        public void Reset()
        {
            // An MCU reset drops PD3 (pull-down on the VBAT enable): the module loses power.
            vbat = false;
            keyT0 = resetT0 = -1;
            if(moduleOn)
            {
                SetModule(false, 0, "MCU reset removed VBAT");
            }
            else
            {
                Status.Set(true);
            }
        }

        public string State => string.Format("boot={0} on={1} off={2} restart={3}", boots, moduleOn ? 1 : 0, offs, restarted);

        public bool ModuleOn
        {
            get => moduleOn;
            set { SetModule(value, Now, "set by the emulator"); }
        }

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

        private void SetModule(bool on, double t, string why)
        {
            if(on == moduleOn)
            {
                return;
            }
            moduleOn = on;
            if(on)
            {
                boots++;
            }
            else
            {
                offs++;
            }
            Status.Set(!on);   // STATUS pin: low = module on
            Log(t, "module " + (on ? "ON" : "OFF") + ": " + why);
        }

        private void Log(double t, string text)
        {
            history.Add(string.Format(System.Globalization.CultureInfo.InvariantCulture, "t={0:F1} {1}", t, text));
        }

        private readonly IMachine machine;
        private readonly List<string> history = new List<string>();
        private bool vbat, moduleOn;
        private double keyT0 = -1, resetT0 = -1;
        private int boots, offs, restarted;
    }
}
