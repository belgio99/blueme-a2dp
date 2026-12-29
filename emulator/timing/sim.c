// Co-simulation: the machine code of softwire.c's handler (RP2040 core, zero to WS wait states on the
// peripheral bus), the two receiver programs, the wire DMA, the transmit DMA and a host with chosen gaps.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8; typedef int64_t i64;
static u8 ram[0x42000], flash[0x200000];
static u32 A_handler=0x20000630,A_addr=0x200020d4,A_new=0x200020d0,A_ctlin=0x20005afc,A_ctlout=0x20006f4c,A_bulkin=0x20004c88,A_bulkout=0x200056b0,
 A_setuphere=0x200234cc,A_setup=0x200234b8,A_shortlen=0x200235d4,A_start=0x2000af2c,A_clean=0,A_quick=0,A_nextempty=0,A_ack=0x20003a1c,A_nak=0x20010ae4,A_stall=0x200236a4,
 A_tx=0x20024f30,A_crc=0x20009108,A_lo=0x200090c8,A_hi=0x200090a8,A_stats=0x20023680,A_enc=0x100055b8;
static int Lmin=14,Lmax=20,DL=4; static int WS=0, L=16, GLITCH=0; static double PPM=0;
// ---- world
static i64 T; static u32 irqf; static int phase4, phase16;
#define HIST 64
static u8 hist[HIST]; static u8 pins; // bit0 dp, bit1 dm at the PIO (true levels)
static u32 pend;
typedef struct {int pc,delay;u32 x,y,isr,cnt;bool w;} sm_t; static sm_t rx,ed; static bool ed_div;
static u32 fifo[8]; static int fn; static int inj=-1; static bool inj_restart, inj_clear; static u32 clearmask;
static const u16 EDGE[]={0xc022,0x00c1,0xc103,0xc104,0x00cc,0x00cc,0x00cc,0x00cc,0x00cc,0x00cc,0xa126,0x0040,0xa1c3,0xc004,0x4001,0x00ca,0x0006};
static const u16 RXP[]={0xe020,0xa0c3,0xe046,0x20c4,0x0068,0x00c9,0x002a,0x4061,0xa029,0x0027,0x40e1,0x0083};
// transmitter
static u32 phy, ovr; static u32 dread, dleft; static bool dbusy; static i64 dnext, dclear; static i64 phy_at=-1; static u32 phy_new;
static i64 ovr_on, ovr_off, tx_first, tx_last; static u32 pend_ovr; static i64 ovr_t=-1;
// host and native device drive: list of segments
typedef struct {i64 at; int n; u8 s[2200];} seg_t; static seg_t hsegs[12], nseg; static int hn; static void (*hook)(void); // states: bit0 dp bit1 dm, one per bit (16 cycles)
static bool crossing; static bool ovrconf; static int ovr_max; static u8 line; static i64 lasttrans;
#define MAXTR 60000
static i64 trt[MAXTR]; static u8 trs[MAXTR]; static int ntr; static bool conflict; static int starts, ends; static i64 last_end, last_start;
static u8 seg_get(seg_t*g,double t,bool*on){*on=false; if(g->at<0||t<g->at)return 0; int i=(int)((t-g->at)/(16*(1+(g!=&nseg?PPM:0)*1e-6))); if(i>=g->n)return 0; *on=true; return g->s[i];}
static u8 rd8(u32 a){ if(a>=0x20000000&&a<0x20042000)return ram[a-0x20000000]; if(a>=0x10000000&&a<0x10200000)return flash[a-0x10000000]; printf("bad read %08x\n",a);exit(1);}
static u32 rd32m(u32 a){return rd8(a)|rd8(a+1)<<8|rd8(a+2)<<16|(u32)rd8(a+3)<<24;}
static void wr8(u32 a,u8 v){ if(a>=0x20000000&&a<0x20042000){ram[a-0x20000000]=v;return;} printf("bad write %08x\n",a);exit(1);}
static void wr32m(u32 a,u32 v){for(int i=0;i<4;i++)wr8(a+i,v>>8*i);}
static void sm_step(sm_t*s,const u16*p,int wt,int wr,int jmp,bool isrx,int injected){
	u16 i; bool ex=injected>=0;
	if(ex) i=injected; else { if(s->delay){s->delay--;return;} i=p[s->pc]; }
	int op=i>>13,d=(i>>8)&31,nxt=ex?s->pc:(s->pc==wr?wt:s->pc+1); u8 in=~pins&3; bool take=false;
	switch(op){
	case 0:{int c=(i>>5)&7; if(c==0)take=1; else if(c==1)take=!s->x; else if(c==2){take=s->x!=0;s->x--;} else if(c==3)take=!s->y; else if(c==4){take=s->y!=0;s->y--;} else if(c==6)take=in>>jmp&1; if(take)nxt=ex?(i&31):(i&31);break;}
	case 1: if(!(irqf>>(i&7)&1))return; irqf&=~(1u<<(i&7)); break;
	case 2:{int src=(i>>5)&7; u32 v=src==0?in&1:src==3?0:1; if(isrx&&s->cnt>=7&&fn>=8)return; /* full: the program waits here */ if(isrx)s->isr=s->isr>>1|v<<31; else s->isr=s->isr<<1|v; s->cnt++; if(isrx&&s->cnt>=8){if(fn<8)fifo[fn++]=s->isr; else {static int once; if(!once++)printf("RX FIFO overflow\n");} s->isr=0;s->cnt=0;}break;}
	case 5:{int src=i&7; u32 v=src==1?s->x:src==6?s->isr:0; if((i>>3&3)==1)v=~v; if((i>>5&7)==1)s->x=v; else {s->isr=v;s->cnt=0;}break;}
	case 6:{int k=i&7; if(s->w){if(irqf>>k&1)return; s->w=false;} else {irqf|=1u<<k; if(k==3){starts++;last_start=T;} if(k==2){ends++;last_end=T;} if(i&0x20){s->w=true;return;}}break;}
	case 7: if((i>>5&7)==2)s->y=i&31; else s->x=i&31; break;}
	if(!ex){s->delay=d;} s->pc=nxt;
}
static void tick(void){ // one cycle of clk_sys
	T++;
	if(ovr_t>=0&&T>=ovr_t){ if((pend_ovr!=0)!=(ovr!=0)){if(pend_ovr)ovr_on=T;else {ovr_off=T; int x=(int)(T-tx_last); if(x>ovr_max)ovr_max=x;}} ovr=pend_ovr; ovr_t=-1; }
	if(dbusy&&dleft&&T>=dnext&&(T&15)==phase16){ phy_new=rd32m(dread); dread+=4; dleft--; phy_at=T+DL; if(!dleft)dclear=T+DL+2; }
	if(phy_at==T){ phy=phy_new; phy_at=-1; if(ovr){ if((phy&0x300)&&tx_first<0)tx_first=T; if(!(phy&0x300)&&tx_first>=0)tx_last=T; } }
	if(dbusy&&!dleft&&T>=dclear)dbusy=false;
	if(hook)hook(); bool h=false,n; u8 hs=0,ns=seg_get(&nseg,T,&n); for(int i=0;i<hn&&!h;i++)hs=seg_get(&hsegs[i],T,&h); bool us=ovr&&(phy&0x300); u8 l=1;
	if(us)l=(phy>>10&1)|(phy>>11&1)<<1; else if(h)l=hs; else if(n)l=ns;
	if((us&&h&&hs!=l)||(us&&n)||(h&&n))conflict=true;
	if(n&&ovr)ovrconf=true; if(l!=line){crossing=l&&line; line=l;lasttrans=T; if(ntr<MAXTR){trt[ntr]=T;trs[ntr++]=l;}}
	u8 seen=l; if(GLITCH&&T-lasttrans<GLITCH&&crossing)seen=rand()&1?0:3; // both lines cross at different moments
	hist[T%HIST]=seen;
	if(((T-phase4)&3)==0)pins=hist[(T-(L-2)+HIST*4)%HIST];
	ed_div=!ed_div; if(ed_div)sm_step(&ed,EDGE,3,9,1,false,-1);
	int k=inj; inj=-1; sm_step(&rx,RXP,2,8,0,true,k);
	if(inj_restart){rx.isr=0;rx.cnt=0;rx.delay=0;inj_restart=false;}
	if(inj_clear){irqf&=~clearmask;inj_clear=false;}
	if(irqf&4)pend=256; // PIO0_IRQ_1, only looked at
}
static void run_to(i64 t){while(T<t)tick();}
// ---- peripherals
static i64 dvis; static int LAG=-1; // the DMA counter shows its old value, 0, for this long after the start: seen on the real chip
static u32 p_read(u32 a){
	switch(a){
	case 0xe000e018: return (0xffffff-(u32)T)&0xffffff; // SysTick
	case 0x50200004: return (fn?0:1u<<9)|0x0f000d00;
	case 0x50200024: {u32 v=fn?fifo[0]:0; if(fn){fn--;memmove(fifo,fifo+1,fn*4);} return v;}
	case 0x50200030: return irqf;
	case 0xe000e200: return pend;
	case 0x40054028: return (u32)(T/192);
	case 0x50110098: return 0; }
	if((a&0xffff003f)==0x50000008) return T<dvis?0:dleft;
	if((a&0xffff003f)==0x5000000c) return dbusy?1u<<24:0;
	printf("read of %08x\n",a);exit(1);
}
static void p_write(u32 a,u32 v){
	switch(a){
	case 0x502000f0: inj=v; return;
	case 0x50202000: if(v&0x20)inj_restart=true; return;
	case 0x50200030: inj_clear=true; clearmask=v; return;
	case 0x50110074: return; // which bus the controller hears
	case 0x50112080: pend_ovr=ovr|v; ovr_t=T+3; return;
	case 0x50113080: pend_ovr=ovr&~v; ovr_t=T+3; return;
	case 0xe000e280: pend=irqf&4?256:0; return;
	case 0xe000e200: return; }
	if((a&0xffff0000)==0x50000000){ if((a&63)==0){dread=v;return;} if((a&63)==28){dleft=v;dbusy=true;dnext=T+3;if(LAG<0)LAG=getenv("LAG")?atoi(getenv("LAG")):12;dvis=T+LAG;return;} }
	printf("write of %08x\n",a);exit(1);
}
static bool isper(u32 a){return a>=0x40000000;}
// ---- core
static u32 R[16]; static bool N_,Z,C,V; 
static u32 load(u32 a,int sz){ if(isper(a)){run_to(T+1+(a<0x50000000?3:WS)); u32 v=p_read(a); tick(); return v;} u32 v=0; for(int i=0;i<sz;i++)v|=(u32)rd8(a+i)<<8*i; run_to(T+2); return v;}
static void store(u32 a,u32 v,int sz){ if(isper(a)){run_to(T+1+(a<0x50000000?3:a>=0xe0000000?0:WS)); p_write(a,v); tick(); return;} for(int i=0;i<sz;i++)wr8(a+i,v>>8*i); run_to(T+2);}
static void nz(u32 v){N_=v>>31;Z=!v;}
static u32 addc(u32 a,u32 b,int c,bool f){uint64_t r=(uint64_t)a+b+c; if(f){nz((u32)r);C=r>>32;V=(~(a^b)&(a^(u32)r))>>31;} return (u32)r;}
static bool cond(int c){switch(c){case 0:return Z;case 1:return !Z;case 2:return C;case 3:return !C;case 4:return N_;case 5:return !N_;case 6:return V;case 7:return !V;case 8:return C&&!Z;case 9:return !C||Z;case 10:return N_==V;case 11:return N_!=V;case 12:return !Z&&N_==V;case 13:return Z||N_!=V;}return true;}
#define RET 0xfffffff8u
static bool step(void){ // returns false when the function is over
	u32 pc=R[15]; u16 i=rd8(pc)|rd8(pc+1)<<8; R[15]=pc+2; int c=1; u32 a,b,v; int d=i&7,m=(i>>3)&7,n6=(i>>6)&7,d8=(i>>8)&7,imm8=i&255,imm5=(i>>6)&31;
	switch(i>>12){
	case 0: case 1:
		if((i>>11)==3){ b=(i>>10&1)?(u32)n6:R[n6]; R[d]=(i>>9&1)?addc(R[m],~b,1,true):addc(R[m],b,0,true); }
		else { int op=i>>11; v=R[m]; if(op==0){if(imm5){C=v>>(32-imm5)&1;v<<=imm5;}} else if(op==1){int s=imm5?imm5:32; C=v>>(s-1)&1; v=s==32?0:v>>s;} else {int s=imm5?imm5:32; C=s==32?v>>31:(u32)((int32_t)v>>(s-1))&1; v=s==32?(u32)((int32_t)v>>31):(u32)((int32_t)v>>s);} R[d]=v;nz(v);} break;
	case 2: if(i>>11&1)addc(R[d8],~(u32)imm8,1,true); else {R[d8]=imm8;nz(imm8);} break;
	case 3: R[d8]=(i>>11&1)?addc(R[d8],~(u32)imm8,1,true):addc(R[d8],imm8,0,true); break;
	case 4:
		if((i>>10)==0x10){ int op=(i>>6)&15; a=R[d];b=R[m]; switch(op){
			case 0:a&=b;R[d]=a;nz(a);break; case 1:a^=b;R[d]=a;nz(a);break;
			case 2:b&=255; if(b){C=b<=32?(a>>(32-b))&1:0; a=b<32?a<<b:0;} R[d]=a;nz(a);break;
			case 3:b&=255; if(b){C=b<=32?(a>>(b-1))&1:0; a=b<32?a>>b:0;} R[d]=a;nz(a);break;
			case 4:b&=255; if(b){C=b<32?((u32)((int32_t)a>>(b-1))&1):a>>31; a=b<32?(u32)((int32_t)a>>b):(u32)((int32_t)a>>31);} R[d]=a;nz(a);break; case 5:R[d]=addc(a,b,C,true);break; case 6:R[d]=addc(a,~b,C,true);break; case 8:nz(a&b);break; case 9:R[d]=addc(~b,0,1,true);break;
			case 10:addc(a,~b,1,true);break; case 11:addc(a,b,0,true);break; case 12:a|=b;R[d]=a;nz(a);break; case 13:a*=b;R[d]=a;nz(a);break; case 14:a&=~b;R[d]=a;nz(a);break; case 15:a=~b;R[d]=a;nz(a);break;
			default:printf("alu %d\n",op);exit(1);} }
		else if((i>>10)==0x11){ int op=(i>>8)&3,rm=(i>>3)&15,rd=d|(i>>4&8); u32 x=rm==15?pc+4:R[rm]; if(op==0){R[rd]+=x;if(rd==15){R[15]&=~1u;c=2;}} else if(op==1)addc(R[rd],~x,1,true); else if(op==2){R[rd]=x;if(rd==15){R[15]&=~1u;c=2;}} else { if((x&~1u)==(RET&~1u)){run_to(T+2);return false;} if(i&0x80)R[14]=(pc+2)|1; R[15]=x&~1u;c=2; } }
		else { a=((pc+4)&~3u)+imm8*4; R[d8]=load(a,4); c=0; } break;
	case 5:{ int op=(i>>9)&7; a=R[m]+R[n6]; c=0; if(op==0)store(a,R[d],4); else if(op==1)store(a,R[d],2); else if(op==2)store(a,R[d],1); else if(op==3)R[d]=(int8_t)load(a,1); else if(op==4)R[d]=load(a,4); else if(op==5)R[d]=load(a,2); else if(op==6)R[d]=load(a,1); else R[d]=(int16_t)load(a,2); break;}
	case 6: a=R[m]+imm5*4; c=0; if(i>>11&1)R[d]=load(a,4); else store(a,R[d],4); break;
	case 7: a=R[m]+imm5; c=0; if(i>>11&1)R[d]=load(a,1); else store(a,R[d],1); break;
	case 8: a=R[m]+imm5*2; c=0; if(i>>11&1)R[d]=load(a,2); else store(a,R[d],2); break;
	case 9: a=R[13]+imm8*4; c=0; if(i>>11&1)R[d8]=load(a,4); else store(a,R[d8],4); break;
	case 10: R[d8]=((i>>11&1)?R[13]:((pc+4)&~3u))+imm8*4; break;
	case 11:
		if((i>>8)==0xb0){R[13]+=(i&0x80)?-(int)((i&127)*4):(int)((i&127)*4);}
		else if((i>>9)==0x5a){ int k=0; for(int r=0;r<9;r++)k+=i>>r&1; R[13]-=4*k; u32 s=R[13]; for(int r=0;r<8;r++)if(i>>r&1){wr32m(s,R[r]);s+=4;} if(i>>8&1)wr32m(s,R[14]); c=1+k; }
		else if((i>>9)==0x5e){ int k=0; for(int r=0;r<9;r++)k+=i>>r&1; u32 s=R[13]; for(int r=0;r<8;r++)if(i>>r&1){R[r]=rd32m(s);s+=4;} c=1+k; if(i>>8&1){v=rd32m(s);s+=4;R[13]=s;c=3+k; if((v&~1u)==(RET&~1u)){run_to(T+c);return false;} R[15]=v&~1u;} R[13]=s; }
		else if((i>>8)==0xb2){ int op=(i>>6)&3; v=R[m]; R[d]=op==0?(u32)(int16_t)v:op==1?(u32)(int8_t)v:op==2?(v&0xffff):(v&0xff); }
		else {printf("misc %04x\n",i);exit(1);} break;
	case 12:{ int k=0; u32 s=R[d8]; for(int r=0;r<8;r++)if(i>>r&1){k++; if(i>>11&1)R[r]=rd32m(s); else wr32m(s,R[r]); s+=4;} if(!((i>>11&1)&&(i>>d8&1)))R[d8]=s; c=1+k; break;}
	case 13: if(cond((i>>8)&15)){R[15]=pc+4+(int32_t)(int8_t)imm8*2;c=2;} break;
	case 14: R[15]=pc+4+((int32_t)((u32)i<<21)>>20); c=2; break;
	case 15:{ u16 j=rd8(pc+2)|rd8(pc+3)<<8; if((j&0xd000)==0xd000){ int S=i>>10&1,I1=!((j>>13&1)^S),I2=!((j>>11&1)^S); int32_t o=(int32_t)((u32)(S<<24|I1<<23|I2<<22|(i&0x3ff)<<12|(j&0x7ff)<<1)<<7)>>7; R[14]=(pc+4)|1; R[15]=pc+4+o; c=3; } else {R[15]=pc+4;c=3;} break;}
	}
	run_to(T+c); return true;
}
static int entry_extra; static void stuck(const char*w){ printf("STUCK %s: T %lld pc %08x irqf %x edpc %d w %d rxpc %d fn %d dbusy %d dleft %u hn %d entry %d starts %d ends %d\n",w,(long long)T,R[15],irqf,ed.pc,ed.w,rx.pc,fn,dbusy,dleft,hn,entry_extra,starts,ends); exit(2); }
static void call(u32 f){ R[15]=f; R[14]=RET|1; if(R[13]==0)R[13]=0x20041ff0; i64 t0=T; while(step()){ if(T-t0>3000000)stuck("handler"); } }
static bool masked; static i64 hin,hout; static i64 busy;
static void idle_step(void){ // everything below the handler: just time
	if(!masked&&(irqf&8)){ run_to(T+15+entry_extra); hin=T; u32 save[16]; memcpy(save,R,64); R[13]=0x20041e00; call(A_handler); memcpy(R,save,64); run_to(T+12); hout=T; busy+=hout-hin+15; }
	else tick();
}
static void go(i64 t){while(T<t)idle_step();}
// ---- packets
static u8 crc5(u32 d){u32 c=0x1f;for(int i=0;i<11;i++)c=((c^d>>i)&1)?c>>1^0x14:c>>1;return c^0x1f;}
static u16 crc16(const u8*p,int n){u16 c=0xffff;while(n--){c^=*p++;for(int i=0;i<8;i++)c=c&1?c>>1^0xa001:c>>1;}return ~c;}
static int enc(u8*s,const u8*p,int n){int st=1,ones=0,k=0;for(int i=0;i<n*8;i++){if(p[i/8]>>i%8&1)ones++;else st=3-st,ones=0;s[k++]=st;if(ones==6){st=3-st;s[k++]=st;ones=0;}}s[k++]=0;s[k++]=0;s[k++]=1;return k;}
static i64 send(seg_t*g,i64 at,const u8*p,int n){g->at=at;g->n=enc(g->s,p,n);return at+(i64)((g->n-1)*16*(1+(g!=&nseg?PPM:0)*1e-6));} // returns the start of J, the end of the packet
static i64 host(i64 at,const u8*p,int n){ if(hn>=12){memmove(hsegs,hsegs+1,11*sizeof(seg_t));hn=11;} return send(&hsegs[hn++],at,p,n);}
static int tok(u8*p,u8 pid,u32 v){v&=0x7ff;v|=crc5(v)<<11;p[0]=0x80;p[1]=pid;p[2]=v;p[3]=v>>8;return 4;}
static int dat(u8*p,u8 pid,const u8*d,int n){p[0]=0x80;p[1]=pid;memcpy(p+2,d,n);u16 c=crc16(d,n);p[2+n]=c;p[3+n]=c>>8;return n+4;}
static void newworld(void){ T=1000; irqf=0; memset(&rx,0,sizeof rx);memset(&ed,0,sizeof ed); rx.pc=2;rx.y=6; ed.pc=1; fn=0; inj=-1; phy=ovr=0;pend_ovr=0;ovr_t=-1; dbusy=false;dleft=0; hn=0;nseg.at=-1;hook=0; line=1; pins=1; memset(hist,1,sizeof hist); phase4=rand()&3; phase16=rand()&15; conflict=ovrconf=false; ovr_max=-999; ntr=0; tx_first=-1; entry_extra=rand()%6; masked=false; starts=ends=0; busy=0; ed_div=rand()&1;
	wr8(A_addr,1);wr8(A_addr+1,2);wr8(A_new,0xff);wr8(A_new+1,0xff); memset(ram+(A_ctlin-0x20000000),0,0x1450);memset(ram+(A_ctlout-0x20000000),0,0x88);memset(ram+(A_bulkin-0x20000000),0,0xa28);memset(ram+(A_bulkout-0x20000000),0,0x44);wr8(A_setuphere,0);wr8(A_setuphere+1,0); { u32 v=2|3<<7; wr32m(A_quick,v|crc5(v)<<11); wr32m(A_quick+4,A_nak); wr32m(A_quick+8,0); }memset(ram+(A_stats-0x20000000),0,32); L=Lmin+rand()%(Lmax-Lmin+1); }
static u32 stat(int i){return rd32m(A_stats+4*i);} enum{PK,TK,AN,NK,AC,LO,BA,SL};
static u8 wavebuf[4096];
static int soft_encode(u32 to,const u8*p,int n){ memcpy(ram+0x3f000,p,n); R[0]=to;R[1]=0x2003f000;R[2]=n; R[13]=0x20041ff0; call(A_enc); return R[0]; }

static u8 at(i64 t){ int lo=0,hi=ntr; while(lo<hi){int m=(lo+hi)/2; if(trt[m]<=t)lo=m+1; else hi=m;} return lo?trs[lo-1]:1; }
// The packet that begins on the wire after t0: first K, bytes, start of the J at its end. As a host would read it, in the middle of the bits.
static int hear(i64 t0,i64 t1,u8*out,i64*k,i64*j){ int i=0; while(i<ntr&&(trt[i]<t0||trs[i]!=2))i++; if(i>=ntr||trt[i]>t1)return 0; *k=trt[i]; int last=1,ones=0,bits=0,n=0; u32 v=0; i64 t=*k+8;
	for(;;t+=16){ u8 s=at(t); if(s==0||n>=300||t>T+100000)break; int one=s==last; last=s; if(ones==6){ones=0;continue;} ones=one?ones+1:0; v=v>>1|(one?128:0); if(++bits==8){out[n++]=v;bits=0;v=0;} }
	while(at(t)==0){t++; if(t>T+100000)stuck("hear");} *j=t; return n; }
static bool same(const u8*a,int n,const u8*b,int m){return n==m&&!memcmp(a,b,n);}
static void load_elf(const char*f){ FILE*h=fopen(f,"rb"); static u8 e[8000000]; size_t n=fread(e,1,sizeof e,h); fclose(h); (void)n; u32 ph=*(u32*)(e+28); int c=*(u16*)(e+44); for(int i=0;i<c;i++){u32*p=(u32*)(e+ph+32*i); if(p[0]!=1)continue; u32 o=p[1],va=p[2],fs=p[4]; if(!fs)continue; if(va>=0x20000000)memcpy(ram+(va-0x20000000),e+o,fs); else memcpy(flash+(va-0x10000000),e+o,fs);} }
static void setup_tables(void){ // what softwire_init does
	wr32m(A_start,0x0002); wr32m(A_clean,0x0000); wr32m(A_tx,2); // decoder at 0 in this PIO; transmit channel 2
	u8 p[2]={0x80,0xd2}; soft_encode(A_ack,p,2); p[1]=0x5a; soft_encode(A_nak,p,2); p[1]=0x1e; wr32m(A_shortlen,soft_encode(A_stall,p,2));
	for(int i=0;i<64;i++)wr8(A_lo+i,crc5(i)); for(int i=0;i<32;i++)wr8(A_hi+i,crc5(i<<6)^crc5(0));
	for(int i=0;i<256;i++){u16 v=i;for(int k=0;k<8;k++)v=v&1?v>>1^0xa001:v>>1;wr8(A_crc+2*i,v);wr8(A_crc+2*i+1,v>>8);} }
static void put_in(u32 e,const u8*d,int n,bool toggle){ u8 p[80]; int k=dat(p,toggle?0x4b:0xc3,d,n); u32 l=soft_encode(e,p,k); wr32m(e+0xa20,l); wr8(e+0xa24,toggle); if(e==A_bulkin){wr32m(A_quick+4,e);wr32m(A_quick+8,l);wr8(A_nextempty,0);} }
#include "tests.h"
