#!/usr/bin/env python3
"""gen.py OUT.dtb FRAMEBUFFER BASE --usb: describes the phone to linux. Called by sp1n-run.sh."""
import struct, subprocess, sys, os, time
IMG,RAMFS=os.environ['SP1N_IMAGE'],os.environ['SP1N_STARTUP']
BASE=0x8dc400000
FB=0xb8000000
_placeholder=0
ARGS='console=tty0 loglevel=8 panic=10 reboot=warm fbcon=font:TER16x32 consoleblank=0 systemd.gpt_auto=0 cpufreq.default_governor='+os.environ.get('QKX_GOVERNOR','userspace')+' '+os.environ.get('QKX_ARGS','')
# usb: serial + network, under the id the menu looks for; fixed made-up addresses, so the laptop knows it again
ARGS+=' g_cdc.idProduct=0xa4a7 g_cdc.dev_addr=02:53:32:33:00:01 g_cdc.host_addr=02:53:32:33:00:02 qkx.time=%d'%(time.time()+10)
DTC='dtc'
with_usb = '--usb' in sys.argv[1:]
args=[a for a in sys.argv[1:] if a != '--usb']
# QKX_MAP: file with the reserved place, in blocks of 4096 bytes on sda: first line 'limits START COUNT', then 'START COUNT' each
MAP=''
if os.environ.get('QKX_MAP'):
    rows=[l.split() for l in open(os.environ['QKX_MAP']) if l.strip()]
    assert rows[0][0]=='limits' and len(rows)>1, 'bad map'
    lim=[int(x) for x in rows[0][1:]]; parts=[(int(a),int(b)) for a,b in rows[1:]]
    assert len(parts)<=1024 and all(b>0 and a>=lim[0] and a+b<=lim[0]+lim[1] for a,b in parts), 'map leaves userdata'
    sp=sorted(parts); assert all(sp[i][0]+sp[i][1]<=sp[i+1][0] for i in range(len(sp)-1)), 'map overlaps itself'
    c=lambda v:'0x%x 0x%x'%(v>>32,v&0xffffffff)
    MAP='qkx,write-limits = <%s %s>;\n        qkx,write-map = <%s>;'%(c(lim[0]),c(lim[1]),' '.join(c(a)+' '+c(b) for a,b in parts))
out=args[0]
fb=int(args[1],0) if len(args)>1 else FB
BASE=int(args[2],0) if len(args)>2 else 0x8dc400000
# parse image header
with open(IMG,'rb') as f: kh=f.read(64)
image_size=struct.unpack_from('<Q',kh,16)[0]
ksize=os.path.getsize(IMG)
rsize=os.path.getsize(RAMFS)
rd=(0 + image_size + 0xfff) & ~0xfff
initrd=BASE+rd
dt=rd+((rsize+0xfff)&~0xfff)
dtb_addr=BASE+dt
# memory placeholder cells
entries=int(__import__('os').environ.get('QKX_MEM_ENTRIES','1024'))  # as many as the loader has (QKX_MEM_ENTRIES in loader.c)
cells=[0]*(4*entries)
cells[0]=0x51a0c0de
cells[1]=0xc0de0000
cells[4*(entries-1)]=0x51a0c0de
toks=['0x%08x'%c for c in cells]
memlines='\n'.join(' '.join(toks[i:i+16]) for i in range(0,len(toks),16))
dts=f'''/dts-v1/;
/ {{
    #address-cells = <2>;
    #size-cells = <2>;
    model = "Samsung Galaxy S23 Ultra kexec payload";
    compatible = "samsung,dm3q", "qcom,sm8550";
    interrupt-parent = <&intc>;

    chosen {{
        #address-cells = <2>;
        #size-cells = <2>;
        ranges;
        bootargs = "{ARGS}";
        linux,initrd-start = <0x{initrd>>32:x} 0x{initrd&0xffffffff:x}>;
        linux,initrd-end = <0x{(initrd+rsize)>>32:x} 0x{(initrd+rsize)&0xffffffff:x}>;
        framebuffer@{fb:x} {{
            compatible = "simple-framebuffer";
            reg = <0x{fb>>32:x} 0x{fb&0xffffffff:x} 0x0 0x{4352*2316:x}>;
            width = <1080>;
            height = <2316>;
            stride = <4352>;
            format = "x8r8g8b8";
        }};
    }};

    memory@0 {{
        device_type = "memory";
        reg = <
{memlines}
        >;
    }};

    reserved-memory {{
        #address-cells = <2>;
        #size-cells = <2>;
        ranges;
        cmd-db@81c60000 {{ compatible = "qcom,cmd-db"; reg = <0x0 0x81c60000 0x0 0x20000>; no-map; }}; /* names of the power manager's resources */
        gpu_micro_code_mem: gpu-micro-code@9b09a000 {{ reg = <0x0 0x9b09a000 0x0 0x2000>; no-map; }}; /* only the secure firmware and the graphics chip use it */
        splash_region: splash@{fb:x} {{
            reg = <0x{fb>>32:x} 0x{fb&0xffffffff:x} 0x0 0x{4352*2316:x}>;
            no-map;
        }};
    }};

    cpus {{
        #address-cells = <2>;
        #size-cells = <0>;
        cpu0: cpu@0 {{
            device_type = "cpu";
            compatible = "arm,cortex-a510";
            reg = <0x0 0x0>;
            enable-method = "psci";
        }};
        cpu1: cpu@100 {{
            device_type = "cpu";
            compatible = "arm,cortex-a510";
            reg = <0x0 0x100>;
            enable-method = "psci";
        }};
        cpu2: cpu@200 {{
            device_type = "cpu";
            compatible = "arm,cortex-a510";
            reg = <0x0 0x200>;
            enable-method = "psci";
        }};
        cpu3: cpu@300 {{
            device_type = "cpu";
            compatible = "arm,cortex-a715";
            reg = <0x0 0x300>;
            enable-method = "psci";
        }};
        cpu4: cpu@400 {{
            device_type = "cpu";
            compatible = "arm,cortex-a715";
            reg = <0x0 0x400>;
            enable-method = "psci";
        }};
        cpu5: cpu@500 {{
            device_type = "cpu";
            compatible = "arm,cortex-a715";
            reg = <0x0 0x500>;
            enable-method = "psci";
        }};
        cpu6: cpu@600 {{
            device_type = "cpu";
            compatible = "arm,cortex-a715";
            reg = <0x0 0x600>;
            enable-method = "psci";
        }};
        cpu7: cpu@700 {{
            device_type = "cpu";
            compatible = "arm,cortex-x3";
            reg = <0x0 0x700>;
            enable-method = "psci";
        }};
    }};

    psci {{
        compatible = "arm,psci-1.0";
        method = "smc";
    }};

    intc: interrupt-controller@17100000 {{
        compatible = "arm,gic-v3";
        reg = <0x0 0x17100000 0x0 0x10000>, <0x0 0x17180000 0x0 0x200000>;
        #interrupt-cells = <4>;
        interrupt-controller;
        #redistributor-regions = <1>;
        redistributor-stride = <0x0 0x40000>;
        interrupts = <1 9 8 0>;
        #address-cells = <2>;
        #size-cells = <2>;
        ranges;
        ppi-partitions {{
            ppi_cluster0: interrupt-partition-0 {{ affinity = <&cpu0 &cpu1 &cpu2>; }};
            ppi_cluster1: interrupt-partition-1 {{ affinity = <&cpu3 &cpu4>; }};
            ppi_cluster2: interrupt-partition-2 {{ affinity = <&cpu5 &cpu6>; }};
            ppi_cluster3: interrupt-partition-3 {{ affinity = <&cpu7>; }};
        }};
    }};

    usb_ref_clk: usb-ref-clk {{
        compatible = "fixed-clock";
        #clock-cells = <0>;
        clock-frequency = <19200000>;
    }};

    usb_vdd_reg: usb-vdd-reg {{
        compatible = "regulator-fixed";
        regulator-name = "usb_vdd";
        regulator-min-microvolt = <1800000>;
        regulator-max-microvolt = <1800000>;
        regulator-always-on;
        regulator-boot-on;
    }};

    usb_vdda12_reg: usb-vdda12-reg {{
        compatible = "regulator-fixed";
        regulator-name = "usb_vdda12";
        regulator-min-microvolt = <1200000>;
        regulator-max-microvolt = <1200000>;
        regulator-always-on;
        regulator-boot-on;
    }};

    /* Not simple-bus: qkx_s23.c starts these on command. */
    qkx-usb-a {{
        compatible = "qkx,usb-a";
        #address-cells = <2>;
        #size-cells = <2>;
        interrupt-parent = <&intc>;
        ranges;
        usb@a600000 {{
            compatible = "qcom,sm8550-dwc3", "qcom,snps-dwc3";
            reg = <0x0 0x0a600000 0x0 0xfc100>;
            interrupts = <0 133 4 0>;
            dr_mode = "peripheral";
            maximum-speed = "high-speed";
            qcom,select-utmi-as-pipe-clk;
            snps,hird-threshold = /bits/ 8 <0x0>;
            snps,usb2-gadget-lpm-disable;
            snps,dis_u2_susphy_quirk;
            snps,dis_enblslpm_quirk;
            snps,dis-u1-entry-quirk;
            snps,dis-u2-entry-quirk;
            snps,is-utmi-l1-suspend;
            snps,has-lpm-erratum;
            dma-coherent;
            tx-fifo-resize;
        }};
    }};

    qkx-usb-b {{
        compatible = "qkx,usb-b";
        #address-cells = <2>;
        #size-cells = <2>;
        interrupt-parent = <&intc>;
        ranges;
        usb_1_hsphy: phy@88e3000 {{
            compatible = "qcom,sm8550-snps-eusb2-phy";
            reg = <0x0 0x088e3000 0x0 0x154>;
            #phy-cells = <0>;
            clocks = <&usb_ref_clk>;
            clock-names = "ref";
            vdd-supply = <&usb_vdd_reg>;
            vdda12-supply = <&usb_vdda12_reg>;
        }};
        usb@a600000 {{
            compatible = "qcom,sm8550-dwc3", "qcom,snps-dwc3";
            reg = <0x0 0x0a600000 0x0 0xfc100>;
            interrupts = <0 133 4 0>;
            dr_mode = "peripheral";
            maximum-speed = "high-speed";
            qcom,select-utmi-as-pipe-clk;
            phys = <&usb_1_hsphy>;
            phy-names = "usb2-phy";
            snps,hird-threshold = /bits/ 8 <0x0>;
            snps,usb2-gadget-lpm-disable;
            snps,dis_u2_susphy_quirk;
            snps,dis_enblslpm_quirk;
            snps,dis-u1-entry-quirk;
            snps,dis-u2-entry-quirk;
            snps,is-utmi-l1-suspend;
            snps,has-lpm-erratum;
            dma-coherent;
            tx-fifo-resize;
        }};
    }};

    ufs_ref_clk: ufs-ref-clk {{
        compatible = "fixed-clock";
        #clock-cells = <0>;
        clock-frequency = <38400000>;
    }};
    ufs_core_clk: ufs-core-clk {{
        compatible = "fixed-clock";
        #clock-cells = <0>;
        clock-frequency = <300000000>;
    }};
    /* The clocks themselves are switched on by "!ufs-clocks"; these only tell the driver the rates. */
    qkx-ufs {{
        compatible = "qkx,ufs";
        {MAP}
        #address-cells = <2>;
        #size-cells = <2>;
        interrupt-parent = <&intc>;
        ranges;
        ufs_mem_phy: phy@1d80000 {{
            compatible = "qcom,sm8550-qmp-ufs-phy";
            reg = <0x0 0x01d80000 0x0 0x2000>;
            clocks = <&ufs_ref_clk>, <&ufs_ref_clk>, <&ufs_ref_clk>;
            clock-names = "ref", "ref_aux", "qref";
            resets = <&ufs_mem_hc 0>;
            reset-names = "ufsphy";
            #clock-cells = <1>;
            #phy-cells = <0>;
        }};
        ufs_mem_hc: ufshc@1d84000 {{
            compatible = "qcom,sm8550-ufshc", "qcom,ufshc", "jedec,ufs-2.0";
            reg = <0x0 0x01d84000 0x0 0x3000>;
            interrupts = <0 265 4 0>;
            phys = <&ufs_mem_phy>;
            phy-names = "ufsphy";
            lanes-per-direction = <2>;
            #reset-cells = <1>;
            dma-coherent;
            limit-hs-gear = <3>;
            clock-names = "core_clk", "bus_aggr_clk", "iface_clk", "core_clk_unipro", "ref_clk",
                          "tx_lane0_sync_clk", "rx_lane0_sync_clk", "rx_lane1_sync_clk";
            clocks = <&ufs_core_clk>, <&ufs_core_clk>, <&ufs_core_clk>, <&ufs_core_clk>, <&ufs_ref_clk>,
                     <&ufs_mem_phy 2>, <&ufs_mem_phy 0>, <&ufs_mem_phy 1>;
            freq-table-hz = <300000000 300000000>, <0 0>, <0 0>, <300000000 300000000>, <0 0>, <0 0>, <0 0>, <0 0>;
        }};
    }};

    timer {{
        compatible = "arm,armv8-timer";
        interrupts = <1 13 8 0>, <1 14 8 0>, <1 11 8 0>, <1 10 8 0>;
        interrupt-parent = <&intc>;
    }};
}};
'''
if with_usb:
    dts=dts.replace('console=tty0 ','console=tty0 ').replace('    usb-ref-clk {{','    usb_ref_clk: usb-ref-clk {{')
else:
    a=dts.find('    usb_ref_clk: usb-ref-clk {')
    b=dts.find('    timer {')
    if a>=0 and b>a:
        dts=dts[:a]+dts[b:]
    else:
        a=dts.find('    usb-ref-clk {')
        b=dts.find('    timer {')
        if a>=0 and b>a:
            dts=dts[:a]+dts[b:]
# cpu speeds and temperatures (values: linux-7.4/arch/arm64/boot/dts/qcom/sm8550.dtsi); both start on command, see qkx_s23.c
import re
def cpu(m):
    n=int(m[1]); dom,cap,pw=((0,326,251) if n<3 else (1,693,447) if n<7 else (2,1024,1057))
    return m[0]+f'\n            qcom,freq-domain = <&cpufreq_hw {dom}>;\n            capacity-dmips-mhz = <{cap}>;\n            dynamic-power-coefficient = <{pw}>;\n            #cooling-cells = <2>;'
dts,n=re.subn(r'cpu\d: cpu@(\d)(?:00)? \{',cpu,dts); assert n==8
cpus=lambda r:', '.join(f'<&cpu{i} 0xffffffff 0xffffffff>' for i in r)
zones=''
for name,s,i,cool in [('soc',0,0,''),('cpu0',1,1,'0'),('cpu1',1,2,'12'),('cpu2',1,3,'12')]+[(f'cpu{c}-{e}',0,5+2*(c-3)+k,'3456') for c in range(3,7) for k,e in enumerate(('top','bottom'))]+[(f'cpu7-{e}',0,13+k,'7') for k,e in enumerate(('top','middle','bottom'))]+[('memory',1,9,''),('gpu',2,1,''),('modem',1,10,'')]:
    trips='hot: hot { temperature = <85000>; hysteresis = <3000>; type = "passive"; };'.replace('hot: ',f'{name.replace("-","_")}_hot: ') if cool and cool!='0' else ''
    maps=f'cooling-maps {{ map0 {{ trip = <&{name.replace("-","_")}_hot>; cooling-device = {cpus(cool)}; }}; }};' if trips else ''
    zones+=f"""        {name}-thermal {{ polling-delay-passive = <250>; polling-delay = <0>; thermal-sensors = <&tsens{s} {i}>;
            trips {{ {trips} crit {{ temperature = <108000>; hysteresis = <1000>; type = "critical"; }}; }}; {maps} }};\n"""
sens=''.join(f"""        tsens{i}: thermal-sensor@{0xc271000+i*0x1000:x} {{
            compatible = "qcom,sm8550-tsens", "qcom,tsens-v2";
            reg = <0x0 0x{0xc271000+i*0x1000:x} 0x0 0x1000>, <0x0 0x{0xc222000+i*0x1000:x} 0x0 0x1000>;
            #qcom,sensors = <16>;
            interrupts = <0 {506+i} 4 0>, <0 {640+i} 4 0>;
            interrupt-names = "uplow", "critical";
            #thermal-sensor-cells = <1>;
        }};\n""" for i in range(3))
extra=f"""
    qkx-temps {{
        compatible = "qkx,temps"; #address-cells = <2>; #size-cells = <2>; interrupt-parent = <&intc>; ranges;
{sens}    }};
    cpu_xo: cpu-xo {{ compatible = "fixed-clock"; #clock-cells = <0>; clock-frequency = <19200000>; }};
    cpu_gpll0: cpu-gpll0 {{ compatible = "fixed-clock"; #clock-cells = <0>; clock-frequency = <600000000>; }};
    qkx-cpufreq {{
        compatible = "qkx,cpufreq"; #address-cells = <2>; #size-cells = <2>; interrupt-parent = <&intc>; ranges;
        cpufreq_hw: cpufreq@17d91000 {{
            compatible = "qcom,sm8550-cpufreq-epss", "qcom,cpufreq-epss";
            reg = <0x0 0x17d91000 0x0 0x1000>, <0x0 0x17d92000 0x0 0x1000>, <0x0 0x17d93000 0x0 0x1000>;
            reg-names = "freq-domain0", "freq-domain1", "freq-domain2";
            clocks = <&cpu_xo>, <&cpu_gpll0>; clock-names = "xo", "alternate";
            interrupts = <0 30 4 0>, <0 31 4 0>, <0 19 4 0>;
            interrupt-names = "dcvsh-irq-0", "dcvsh-irq-1", "dcvsh-irq-2";
            #freq-domain-cells = <1>; #clock-cells = <1>;
        }};
    }};
    /* Pins, buttons, battery, touch: values from sm8550.dtsi, pm8550.dtsi, pmk8550.dtsi and Android's own tree.
     * The two buses are driven pin by pin, so no Qualcomm bus engine, clocks or DMA are needed. */
    qkx-pins {{
        compatible = "qkx,pins"; #address-cells = <2>; #size-cells = <2>; interrupt-parent = <&intc>; ranges;
        tlmm: pinctrl@f100000 {{
            compatible = "qcom,sm8550-tlmm";
            reg = <0x0 0x0f100000 0x0 0x300000>;
            interrupts = <0 208 4 0>;
            gpio-controller; #gpio-cells = <2>; interrupt-controller; #interrupt-cells = <2>;
            gpio-ranges = <&tlmm 0 0 211>;
            gpio-reserved-ranges = <36 4>, <50 2>, <64 2>;
            bat_i2c: bat-i2c-state {{ pins = "gpio206", "gpio207"; function = "gpio"; drive-strength = <2>; bias-pull-up; }};
            touch_out: touch-out-state {{ pins = "gpio45", "gpio46", "gpio47"; function = "gpio"; drive-strength = <6>; bias-disable; }};
            touch_in: touch-in-state {{ pins = "gpio44", "gpio25"; function = "gpio"; drive-strength = <2>; bias-disable; }};
        }};
    }};
    qkx-battery-bus {{
        compatible = "qkx,battery-bus"; #address-cells = <2>; #size-cells = <2>; ranges;
        i2c-battery {{
            compatible = "i2c-gpio"; #address-cells = <1>; #size-cells = <0>;
            pinctrl-names = "default"; pinctrl-0 = <&bat_i2c>;
            sda-gpios = <&tlmm 206 6>; scl-gpios = <&tlmm 207 6>;
            i2c-gpio,delay-us = <5>;
            battery@36 {{ compatible = "qkx,battery"; reg = <0x36>; }};
        }};
    }};
    qkx-touch-bus {{
        compatible = "qkx,touch-bus"; #address-cells = <2>; #size-cells = <2>; ranges;
        spi-touch {{
            compatible = "spi-gpio"; #address-cells = <1>; #size-cells = <0>;
            pinctrl-names = "default"; pinctrl-0 = <&touch_out &touch_in>;
            miso-gpios = <&tlmm 44 0>; mosi-gpios = <&tlmm 45 0>; sck-gpios = <&tlmm 46 0>; cs-gpios = <&tlmm 47 1>;
            num-chipselects = <1>;
            touchscreen@0 {{ compatible = "qkx,touch"; reg = <0>; spi-max-frequency = <10000000>; interrupt-parent = <&tlmm>; interrupts = <25 8>; }};
        }};
    }};
    qkx-pmic {{
        compatible = "qkx,pmic"; #address-cells = <2>; #size-cells = <2>; interrupt-parent = <&intc>; ranges;
        pdc: interrupt-controller@b220000 {{
            compatible = "qcom,sm8550-pdc", "qcom,pdc";
            reg = <0x0 0x0b220000 0x0 0x10000>, <0x0 0x174000f0 0x0 0x64>;
            qcom,pdc-ranges = <0 480 94>, <94 609 31>, <125 63 1>, <126 716 12>, <138 251 5>;
            #interrupt-cells = <2>; interrupt-parent = <&intc>; interrupt-controller;
        }};
        spmi_bus: spmi@c400000 {{
            compatible = "qcom,spmi-pmic-arb";
            reg = <0x0 0x0c400000 0x0 0x3000>, <0x0 0x0c500000 0x0 0x400000>, <0x0 0x0c440000 0x0 0x80000>,
                  <0x0 0x0c4c0000 0x0 0x10000>, <0x0 0x0c42d000 0x0 0x4000>;
            reg-names = "core", "chnls", "obsrvr", "intr", "cnfg";
            interrupt-names = "periph_irq"; interrupts-extended = <&pdc 1 4>;
            qcom,ee = <0>; qcom,channel = <0>;
            #address-cells = <2>; #size-cells = <0>; interrupt-controller; #interrupt-cells = <4>;
            pmic@0 {{
                compatible = "qcom,pm8550", "qcom,spmi-pmic"; reg = <0x0 0>; #address-cells = <1>; #size-cells = <0>;
                pon@1300 {{
                    compatible = "qcom,pmk8350-pon"; reg = <0x1300>, <0x800>; reg-names = "hlos", "pbs";
                    pwrkey {{ compatible = "qcom,pmk8350-pwrkey"; interrupts = <0x0 0x13 0x7 3>; linux,code = <116>; }};
                    resin {{ compatible = "qcom,pmk8350-resin"; interrupts = <0x0 0x13 0x6 3>; linux,code = <114>; }};
                }};
            }};
            pmic@1 {{
                compatible = "qcom,pm8550", "qcom,spmi-pmic"; reg = <0x1 0>; #address-cells = <1>; #size-cells = <0>;
                pm8550_gpios: gpio@8800 {{
                    compatible = "qcom,pm8550-gpio", "qcom,spmi-gpio"; reg = <0x8800>;
                    gpio-controller; gpio-ranges = <&pm8550_gpios 0 0 12>; #gpio-cells = <2>; interrupt-controller; #interrupt-cells = <2>;
                    vol_up: vol-up-state {{ pins = "gpio6"; function = "normal"; power-source = <1>; bias-pull-up; input-enable; }};
                }};
            }};
        }};
        gpio-keys {{
            compatible = "gpio-keys"; pinctrl-names = "default"; pinctrl-0 = <&vol_up>;
            volume-up {{ label = "volume up"; gpios = <&pm8550_gpios 6 1>; linux,code = <115>; debounce-interval = <15>; }};
        }};
    }};
    thermal-zones {{
{zones}    }};
"""
a='    timer {\n'; assert dts.count(a)==1; dts=dts.replace(a,extra+a)
if os.environ.get('QKX_JUMP')=='1': # core 0 resets the phone when it is started
    a='reg = <0x0 0x0>;\n            enable-method'; assert dts.count(a)==1; dts=dts.replace(a,'status = "fail";\n            '+a); dts=dts.replace('<&cpu0 &cpu1 &cpu2>','<&cpu1 &cpu2>')
dts_path=os.path.splitext(out)[0]+'.dts'
open(dts_path,'w').write(dts)
subprocess.check_call([DTC,'-q','-@','-I','dts','-O','dtb','-o',out,dts_path])
size=os.path.getsize(out)
print(f'image_size=0x{image_size:x} ksize=0x{ksize:x} rsize=0x{rsize:x} rd=0x{rd:x} dt=0x{dt:x}')
print(f'base=0x{BASE:x} entry=0x{BASE:x} initrd=0x{initrd:x} dtb=0x{dtb_addr:x} dtsize=0x{size:x}')
# verify magic placeholder at data offset
b=open(out,'rb').read()
magic=bytes.fromhex('51a0c0dec0de0000')
idx=b.find(magic)
print('magic at',hex(idx),'endcheck',b[idx+16*(entries-1):idx+16*(entries-1)+4].hex() if idx>=0 else None)
print('expected endcheck 51a0c0de')

assert idx>=0 and b[idx+16*(entries-1):idx+16*(entries-1)+4].hex()=='51a0c0de'
WINDOW=int(os.environ.get('QKX_WINDOW','0x1000000'),0)
assert dtb_addr+size<=BASE+WINDOW, 'payload is larger than its window'
