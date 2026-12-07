using System.Collections.Generic;
using Antmicro.Renode.Core;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.Bus;
using Antmicro.Renode.Time;

namespace Antmicro.Renode.Peripherals.Timers
{
    public class STM32G0_BasicTimer : IDoubleWordPeripheral, IWordPeripheral, IKnownSize
    {
        public STM32G0_BasicTimer(IMachine machine, ulong frequency = 64000000)
        {
            IRQ = new GPIO();
            TRGO = new GPIO();
            counter = new LimitTimer(machine.ClockSource, frequency, this, "counter",
                limit: 0x10000, direction: Direction.Ascending, enabled: false,
                workMode: WorkMode.Periodic, eventEnabled: true);
            counter.LimitReached += OnOverflow;
            Reset();
        }

        public GPIO IRQ { get; }
        public GPIO TRGO { get; }
        public long Size => 0x400;

        // Number of TRGO pulses produced since reset (for tests).
        public ulong TrgoCount { get; private set; }
        // Number of update events since reset (for tests).
        public ulong UpdateCount { get; private set; }

        public void Reset()
        {
            counter.Enabled = false;
            counter.Value = 0;
            counter.Divider = 1;
            counter.Limit = 0x10000;
            cr1 = cr2 = dier = sr = 0;
            psc = pscShadow = 0;
            arr = arrShadow = 0xFFFF;
            TrgoCount = UpdateCount = 0;
            IRQ.Unset();
            TRGO.Unset();
        }

        public uint ReadDoubleWord(long offset)
        {
            switch(offset)
            {
            case CR1: return cr1;
            case CR2: return cr2;
            case DIER: return dier;
            case SR: return sr;
            case EGR: return 0;
            case CNT:
                var cnt = (uint)counter.Value & 0xFFFF;
                if((cr1 & UIFREMAP) != 0 && (sr & UIF) != 0)
                {
                    cnt |= 0x80000000u;
                }
                return cnt;
            case PSC: return psc;
            case ARR: return arr;
            default:
                this.Log(LogLevel.Warning, "Read from unhandled register 0x{0:X}", offset);
                return 0;
            }
        }

        public void WriteDoubleWord(long offset, uint value)
        {
            switch(offset)
            {
            case CR1:
            {
                var wasEnabled = (cr1 & CEN) != 0;
                cr1 = value & 0x08FF;
                if((cr1 & ARPE) == 0)
                {
                    LoadArr(arr);   // ARR not buffered: takes effect at once
                }
                var enabled = (cr1 & CEN) != 0;
                counter.Enabled = enabled;
                if(enabled != wasEnabled && Mms == 1)
                {
                    TRGO.Set(enabled);
                    if(enabled)
                    {
                        TrgoCount++;
                    }
                }
                break;
            }
            case CR2:
                cr2 = value & 0x70;
                break;
            case DIER:
                dier = value & 0x101;
                if((dier & UDE) != 0)
                {
                    this.Log(LogLevel.Warning, "Update DMA request (UDE) is not modelled");
                }
                UpdateIrq();
                break;
            case SR:
                sr &= value & UIF;   // rc_w0: writing 0 clears, writing 1 keeps
                UpdateIrq();
                break;
            case EGR:
                if((value & UG) != 0)
                {
                    counter.Value = 0;
                    UpdateEvent(fromUg: true);
                }
                break;
            case CNT:
                counter.Value = value & 0xFFFF;
                break;
            case PSC:
                psc = value & 0xFFFF;   // shadow loaded at the next update event
                break;
            case ARR:
                arr = value & 0xFFFF;
                if((cr1 & ARPE) == 0)
                {
                    LoadArr(arr);
                }
                break;
            default:
                this.Log(LogLevel.Warning, "Write 0x{0:X} to unhandled register 0x{1:X}", value, offset);
                break;
            }
        }

        public ushort ReadWord(long offset) => (ushort)ReadDoubleWord(offset);
        public void WriteWord(long offset, ushort value) => WriteDoubleWord(offset, value);

        private uint Mms => (cr2 >> 4) & 7;

        private void OnOverflow()
        {
            if(arrShadow == 0)
            {
                return;   // RM0444: the counter is blocked while ARR = 0, no update events
            }
            if((cr1 & UDIS) == 0)
            {
                UpdateEvent(fromUg: false);
            }
            if((cr1 & OPM) != 0)
            {
                cr1 &= ~CEN;
                counter.Enabled = false;
                counter.Value = 0;
            }
        }

        private void UpdateEvent(bool fromUg)
        {
            UpdateCount++;
            pscShadow = psc;
            counter.Divider = pscShadow + 1u;
            LoadArr(arr);
            if(!fromUg || (cr1 & URS) == 0)
            {
                sr |= UIF;
                UpdateIrq();
            }
            var mms = Mms;
            if(mms == 2 || (fromUg && mms == 0))
            {
                TRGO.Set(true);
                TRGO.Set(false);
                TrgoCount++;
            }
        }

        private void LoadArr(uint value)
        {
            arrShadow = value;
            // ARR = 0 blocks the counter (OnOverflow ignores it); keep the LimitTimer limit valid.
            counter.Limit = arrShadow == 0 ? 0x10000ul : arrShadow + 1ul;
        }

        private void UpdateIrq()
        {
            IRQ.Set((sr & UIF) != 0 && (dier & UIE) != 0);
        }

        private readonly LimitTimer counter;
        private uint cr1, cr2, dier, sr, psc, pscShadow, arr, arrShadow;

        private const long CR1 = 0x00, CR2 = 0x04, DIER = 0x0C, SR = 0x10, EGR = 0x14,
            CNT = 0x24, PSC = 0x28, ARR = 0x2C;
        private const uint CEN = 1u << 0, UDIS = 1u << 1, URS = 1u << 2, OPM = 1u << 3,
            ARPE = 1u << 7, UIFREMAP = 1u << 11;
        private const uint UIE = 1u << 0, UDE = 1u << 8, UIF = 1u << 0, UG = 1u << 0;
    }
}
