using System.Collections.Generic;
using Antmicro.Renode.Core;
using Antmicro.Renode.Core.Structure.Registers;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.Bus;

namespace Antmicro.Renode.Peripherals.Miscellaneous
{
    public class STM32G0B1_RCC : IDoubleWordPeripheral, IKnownSize
    {
        public STM32G0B1_RCC(IMachine machine, long expectedSysclkHz = 64000000, long hseHz = 8000000)
        {
            this.expectedSysclkHz = expectedSysclkHz;
            this.hseHz = hseHz;
            Reset();
        }

        public long Size => 0x400;

        public void Reset()
        {
            regs.Clear();
            regs[CR] = 0x00000500;      // HSION | HSIRDY (RM0444 reset value)
            regs[CFGR] = 0x00000000;
            regs[PLLCFGR] = 0x00001000; // PLLN = 16 (RM0444 reset value)
            regs[CSR] = PINRSTF | PWRRSTF;
            lastSws = 0;
        }

        public uint ReadDoubleWord(long offset)
        {
            regs.TryGetValue(offset, out var v);
            return v;
        }

        public void WriteDoubleWord(long offset, uint value)
        {
            switch(offset)
            {
            case CR:
                value = Mirror(value, 8, 10);   // HSION  -> HSIRDY
                value = Mirror(value, 16, 17);  // HSEON  -> HSERDY
                value = Mirror(value, 24, 25);  // PLLON  -> PLLRDY
                regs[CR] = value;
                return;
            case CFGR:
                var sw = value & 0x7;
                value = (value & ~0x38u) | (sw << 3); // SWS follows SW
                regs[CFGR] = value;
                if(sw != lastSws)
                {
                    lastSws = sw;
                    CheckSysclk(sw);
                }
                return;
            case CSR:
                var flags = regs.TryGetValue(CSR, out var old) ? old & 0xFF000000u : 0;
                if((value & RMVF) != 0)
                {
                    flags = 0;
                }
                value = Mirror(value & 0x00FFFFFFu & ~RMVF, 0, 1); // LSION -> LSIRDY
                regs[CSR] = value | flags;
                return;
            case BDCR:
                regs[BDCR] = Mirror(value, 0, 1);  // LSEON -> LSERDY
                return;
            default:
                regs[offset] = value;
                return;
            }
        }

        private static uint Mirror(uint value, int enableBit, int readyBit)
        {
            return ((value >> enableBit) & 1) != 0 ? value | (1u << readyBit) : value & ~(1u << readyBit);
        }

        private void CheckSysclk(uint sw)
        {
            long hz;
            string source;
            switch(sw)
            {
            case 0:
                // HSISYS = HSI16 / HSIDIV (CR bits 11..13)
                hz = 16000000L >> (int)((regs[CR] >> 11) & 0x7);
                source = "HSISYS";
                break;
            case 1:
                hz = hseHz;
                source = "HSE";
                break;
            case 2:
                var pll = regs[PLLCFGR];
                var input = (pll & 0x3) == 3 ? hseHz : 16000000L;       // PLLSRC: 2 = HSI16, 3 = HSE
                var m = ((pll >> 4) & 0x7) + 1;                        // PLLM
                var n = (pll >> 8) & 0x7F;                             // PLLN
                var r = ((pll >> 29) & 0x7) + 1;                       // PLLR
                hz = input / m * n / r;
                source = "PLLRCLK";
                break;
            case 3:
                hz = 32000;
                source = "LSI";
                break;
            default:
                hz = 32768;
                source = "LSE";
                break;
            }
            if(hz == expectedSysclkHz)
            {
                this.Log(LogLevel.Info, "SYSCLK switched to {0} = {1} Hz (matches the platform)", source, hz);
            }
            else
            {
                this.Log(LogLevel.Error, "SYSCLK switched to {0} = {1} Hz, but the platform's SysTick/timer models are wired for {2} Hz: simulated timing will be wrong",
                    source, hz, expectedSysclkHz);
            }
        }

        private readonly Dictionary<long, uint> regs = new Dictionary<long, uint>();
        private readonly long expectedSysclkHz;
        private readonly long hseHz;
        private uint lastSws;

        private const long CR = 0x00;
        private const long CFGR = 0x08;
        private const long PLLCFGR = 0x0C;
        private const long BDCR = 0x5C;
        private const long CSR = 0x60;
        private const uint RMVF = 1u << 23;
        private const uint PINRSTF = 1u << 26;
        private const uint PWRRSTF = 1u << 27;
    }
}
