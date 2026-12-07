using System.Collections.Generic;
using Antmicro.Renode.Core;
using Antmicro.Renode.Core.Structure.Registers;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.Bus;

namespace Antmicro.Renode.Peripherals.IRQControllers
{
    public class STM32G0B1_EXTI : IDoubleWordPeripheral, IKnownSize, IGPIOReceiver, INumberedGPIOOutput
    {
        public STM32G0B1_EXTI(IMachine machine)
        {
            var conns = new Dictionary<int, IGPIO>();
            for(var i = 0; i < NumberOfLines; i++)
            {
                conns[i] = new GPIO();
            }
            Connections = conns;
            registers = new DoubleWordRegisterCollection(this, BuildRegisters());
            Reset();
        }

        public IReadOnlyDictionary<int, IGPIO> Connections { get; }
        public long Size => 0x400;

        public uint ReadDoubleWord(long offset) => registers.Read(offset);

        public void WriteDoubleWord(long offset, uint value)
        {
            registers.Write(offset, value);
            UpdateOutputs();
        }

        public void Reset()
        {
            registers.Reset();
            ResetState();
            for(var i = 0; i < inputLevel.Length; i++)
            {
                inputLevel[i] = false;
            }
            UpdateOutputs();
        }

        public void OnGPIO(int number, bool value)
        {
            if(number < 0 || number >= inputLevel.Length)
            {
                this.Log(LogLevel.Error, "EXTI input {0} out of range", number);
                return;
            }
            var previous = inputLevel[number];
            inputLevel[number] = value;

            int line;
            if(number < DirectInputBase)
            {
                // GPIO pin input: only the port selected in EXTICR drives the line.
                var port = number / 16;
                line = number % 16;
                if(exticr[line].Value != (ulong)port)
                {
                    return;
                }
            }
            else
            {
                line = number - DirectInputBase;
                if(line < 16 || line >= NumberOfLines)
                {
                    this.Log(LogLevel.Error, "EXTI direct input for line {0} out of range", line);
                    return;
                }
                if(IsDirectLine(line))
                {
                    // Direct lines carry the peripheral's own interrupt level; no edge detection.
                    UpdateOutputs();
                    return;
                }
            }

            if(value && !previous && GetBit(rtsr, line))
            {
                SetBit(rpr, line);
                this.NoisyLog("Rising edge on line {0}", line);
            }
            else if(!value && previous && GetBit(ftsr, line))
            {
                SetBit(fpr, line);
                this.NoisyLog("Falling edge on line {0}", line);
            }
            UpdateOutputs();
        }

        private void UpdateOutputs()
        {
            for(var line = 0; line < NumberOfLines; line++)
            {
                bool level;
                if(IsDirectLine(line))
                {
                    level = inputLevel[DirectInputBase + line] && GetBit(imr, line);
                }
                else
                {
                    level = (GetBit(rpr, line) || GetBit(fpr, line)) && GetBit(imr, line);
                }
                Connections[line].Set(level);
            }
        }

        // Simplification: every line >= 16 is treated as a level ("direct") line that follows its
        // peripheral input. The real G0B1 has a mix of configurable and direct lines above 15
        // (PVD, COMP, RTC, I2C, USART wake-up ...); this firmware does not use any of them for
        // interrupts, so the per-line type is NOT verified against RM0444.
        private static bool IsDirectLine(int line)
        {
            return line >= 16;
        }

        private static bool GetBit(ulong[] reg, int line) => ((reg[line / 32] >> (line % 32)) & 1) != 0;
        private static void SetBit(ulong[] reg, int line) => reg[line / 32] |= 1UL << (line % 32);

        private Dictionary<long, DoubleWordRegister> BuildRegisters()
        {
            var map = new Dictionary<long, DoubleWordRegister>();
            for(var bank = 0; bank < 2; bank++)
            {
                var b = bank;
                var baseOffset = 0x20L * b;
                map[baseOffset + 0x00] = new DoubleWordRegister(this).WithValueField(0, 32, name: "RTSR",
                    valueProviderCallback: _ => rtsr[b], writeCallback: (_, v) => rtsr[b] = v);
                map[baseOffset + 0x04] = new DoubleWordRegister(this).WithValueField(0, 32, name: "FTSR",
                    valueProviderCallback: _ => ftsr[b], writeCallback: (_, v) => ftsr[b] = v);
                map[baseOffset + 0x08] = new DoubleWordRegister(this).WithValueField(0, 32, name: "SWIER",
                    valueProviderCallback: _ => 0,
                    writeCallback: (_, v) =>
                    {
                        // Software trigger: latches as a rising edge on the line (RM0444, EXTI_SWIERx).
                        rpr[b] |= v;
                    });
                map[baseOffset + 0x0C] = new DoubleWordRegister(this).WithValueField(0, 32, name: "RPR",
                    valueProviderCallback: _ => rpr[b], writeCallback: (_, v) => rpr[b] &= ~v); // write 1 to clear
                map[baseOffset + 0x10] = new DoubleWordRegister(this).WithValueField(0, 32, name: "FPR",
                    valueProviderCallback: _ => fpr[b], writeCallback: (_, v) => fpr[b] &= ~v);  // write 1 to clear
            }

            for(var i = 0; i < 4; i++)
            {
                var reg = new DoubleWordRegister(this);
                for(var j = 0; j < 4; j++)
                {
                    reg.WithValueField(8 * j, 8, out exticr[4 * i + j], name: $"EXTI{4 * i + j}");
                }
                map[0x60 + 4 * i] = reg;
            }

            // IMR1 reset value 0xFFF80000 (direct lines unmasked after reset): ASSUMED from the STM32G0
            // family convention, not verified against RM0444. HAL always writes IMR1 explicitly.
            map[0x80] = new DoubleWordRegister(this, 0xFFF80000).WithValueField(0, 32, name: "IMR1",
                valueProviderCallback: _ => imr[0], writeCallback: (_, v) => imr[0] = v);
            map[0x84] = new DoubleWordRegister(this).WithValueField(0, 32, name: "EMR1");
            map[0x90] = new DoubleWordRegister(this).WithValueField(0, 32, name: "IMR2",
                valueProviderCallback: _ => imr[1], writeCallback: (_, v) => imr[1] = v);
            map[0x94] = new DoubleWordRegister(this).WithValueField(0, 32, name: "EMR2");
            return map;
        }

        // The callback-backed registers keep their state in these arrays, which registers.Reset()
        // does not touch, so Reset() clears them here.
        private void ResetState()
        {
            rtsr[0] = rtsr[1] = 0;
            ftsr[0] = ftsr[1] = 0;
            rpr[0] = rpr[1] = 0;
            fpr[0] = fpr[1] = 0;
            imr[0] = 0xFFF80000;
            imr[1] = 0;
        }

        private readonly DoubleWordRegisterCollection registers;
        private readonly IValueRegisterField[] exticr = new IValueRegisterField[16];
        private readonly ulong[] rtsr = new ulong[2];
        private readonly ulong[] ftsr = new ulong[2];
        private readonly ulong[] rpr = new ulong[2];
        private readonly ulong[] fpr = new ulong[2];
        private readonly ulong[] imr = { 0xFFF80000, 0 };
        private readonly bool[] inputLevel = new bool[DirectInputBase + NumberOfLines];

        public const int NumberOfLines = 38;
        public const int DirectInputBase = 96;
    }
}
