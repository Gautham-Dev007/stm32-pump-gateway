using System;
using System.IO;
using System.Text;
using Antmicro.Renode.Core;
using Antmicro.Renode.Logging;
using Antmicro.Renode.Peripherals.I2C;

namespace Antmicro.Renode.Peripherals.Memory
{
    public class AT24C64_WP : II2CPeripheral, IGPIOReceiver
    {
        public AT24C64_WP()
        {
            memory = new byte[Size];
            for(var i = 0; i < Size; i++)
            {
                memory[i] = 0xFF;
            }
            pageBuffer = new byte[PageSize];
            pageDirty = new bool[PageSize];
            wpHigh = true;
            PowerFailAfterPages = -1;
            Reset();
        }

        public void Reset()
        {
            // Bus state only: the array is non-volatile.
            bytesInTransaction = 0;
            ClearPageBuffer();
        }

        public void OnGPIO(int number, bool value)
        {
            if(number == 0)
            {
                wpHigh = value;
            }
        }

        public void Write(byte[] data)
        {
            foreach(var b in data)
            {
                if(bytesInTransaction == 0)
                {
                    addressHigh = b;
                }
                else if(bytesInTransaction == 1)
                {
                    address = ((addressHigh << 8) | b) & (Size - 1);
                    pageBase = address & ~(PageSize - 1);
                }
                else
                {
                    var offset = address & (PageSize - 1);
                    pageBuffer[offset] = b;
                    pageDirty[offset] = true;
                    hasData = true;
                    address = pageBase | ((offset + 1) & (PageSize - 1));  // wraps inside the page
                }
                bytesInTransaction++;
            }
        }

        public byte[] Read(int count = 1)
        {
            var result = new byte[count];
            for(var i = 0; i < count; i++)
            {
                result[i] = memory[address];
                address = (address + 1) & (Size - 1);
            }
            return result;
        }

        public void FinishTransmission()
        {
            if(hasData)
            {
                CommitPage();
            }
            bytesInTransaction = 0;
            ClearPageBuffer();
        }

        public string Dump(int start, int length)
        {
            var sb = new StringBuilder();
            for(var i = 0; i < length; i++)
            {
                var a = (start + i) & (Size - 1);
                if(i % 16 == 0)
                {
                    sb.Append(i == 0 ? "" : "\n").AppendFormat("{0:X4}:", a);
                }
                sb.AppendFormat(" {0:X2}", memory[a]);
            }
            return sb.ToString();
        }

        // Fault injection: change one byte directly (simulates a corrupted cell).
        public void Poke(int address, int value)
        {
            memory[address & (Size - 1)] = (byte)value;
            Save();
        }

        public void Erase()
        {
            for(var i = 0; i < Size; i++)
            {
                memory[i] = 0xFF;
            }
            Save();
        }

        public string PersistFile
        {
            get { return persistFile; }
            set
            {
                persistFile = value;
                if(!string.IsNullOrEmpty(value) && File.Exists(value))
                {
                    var data = File.ReadAllBytes(value);
                    Array.Copy(data, memory, Math.Min(data.Length, Size));
                    this.Log(LogLevel.Info, "Loaded {0} bytes from {1}", Math.Min(data.Length, Size), value);
                }
            }
        }

        public bool WriteProtected => wpHigh;
        public int PageWrites { get; private set; }
        public int RejectedWrites { get; private set; }
        public int LostWrites { get; private set; }
        public int PowerFailAfterPages { get; set; }

        private void CommitPage()
        {
            if(wpHigh)
            {
                RejectedWrites++;
                this.Log(LogLevel.Info, "Write to page 0x{0:X4} ignored: WP is high", pageBase);
                return;
            }
            if(PowerFailAfterPages == 0)
            {
                LostWrites++;
                this.Log(LogLevel.Warning, "Simulated power loss: write to page 0x{0:X4} lost", pageBase);
                return;
            }
            if(PowerFailAfterPages > 0)
            {
                PowerFailAfterPages--;
            }
            for(var i = 0; i < PageSize; i++)
            {
                if(pageDirty[i])
                {
                    memory[pageBase + i] = pageBuffer[i];
                }
            }
            PageWrites++;
            this.Log(LogLevel.Debug, "Programmed page 0x{0:X4}", pageBase);
            Save();
        }

        private void Save()
        {
            if(!string.IsNullOrEmpty(persistFile))
            {
                File.WriteAllBytes(persistFile, memory);
            }
        }

        private void ClearPageBuffer()
        {
            Array.Clear(pageDirty, 0, PageSize);
            hasData = false;
        }

        private readonly byte[] memory;
        private readonly byte[] pageBuffer;
        private readonly bool[] pageDirty;
        private bool hasData;
        private bool wpHigh;
        private int bytesInTransaction;
        private int addressHigh;
        private int address;
        private int pageBase;
        private string persistFile;

        private const int Size = 0x2000;
        private const int PageSize = 32;
    }
}
