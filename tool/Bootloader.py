import serial
import time
import binascii
import struct

def stm32_crc32(bytes_data):
    # 1. 补齐 4 字节对齐（STM32 硬件 CRC 需要按字输入）
    # 既然你已经做了 1024 对齐，这里肯定能整除 4，但这步是防御性编程
    padding = (4 - len(bytes_data) % 4) % 4
    bytes_data += b'\xFF' * padding
    
    crc = 0xFFFFFFFF
    
    # 2. 按 32 位（4字节）为一组处理
    for i in range(0, len(bytes_data), 4):
        # 将 4 个字节转换成一个 32 位整数（小端模式，对应 STM32 在内存中的存储）
        # <I 代表 Little Endian Unsigned Int
        word = struct.unpack('<I', bytes_data[i:i+4])[0]
        
        crc ^= word
        for _ in range(32):
            if crc & 0x80000000:
                crc = (crc << 1) ^ 0x04C11DB7
            else:
                crc = crc << 1
            # 保持 32 位无符号
            crc &= 0xFFFFFFFF
            
    return crc

count = 0

ser = serial.Serial(port='COM11', baudrate=115200) # 实例化一个串口对象

with open('D:/STM32/Test/Bootloader/APP/MDK-ARM/APP_A.bin', 'rb') as f:
    file_data = f.read()
    
remainder = len(file_data) % 1024
if remainder != 0:
    padding_size = 1024 - remainder
    # 追加 0xFF (b'\xff')
    file_data += b'\xff' * padding_size 
    
unsigned_crc = stm32_crc32(file_data)

print(f"原始大小: {len(file_data)-padding_size}, 填充后大小: {len(file_data)}")

for i in range(0, len(file_data), 1024):
    chunk = file_data[i:i + 1024]
    
    ser.write(chunk)
    
    count += len(chunk)
    print(f"当前已发送{count}字节")
    
    if ser.in_waiting > 0:
        recv = ser.read(ser.in_waiting)
        print(f"收到回复: {recv}")
    
    time.sleep(0.25) # 延迟一小会以确保写入完成
    
    
ser.write(struct.pack('<I', unsigned_crc))
print("发送校验和")

time.sleep(2)
if ser.in_waiting > 0:
    print(f"最后回复: {ser.read(ser.in_waiting)}")
        
ser.close() 
print("发送完成")
        
        
        
        


