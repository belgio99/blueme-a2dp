#ifndef STEP
#define STEP 1
#endif
static double pct(int a,int b){return 100.0*a/b;}
static const u8 SET[8]={0x80,6,0,1,0,0,8,0};
static u8 q[100],h[3000]; static i64 K,J;
static bool t_out(int gap,bool setup,double*resp){ newworld(); go(T+40+rand()%64); int n=tok(q,setup?0x2d:0xe1,setup?1:(2|2<<7)); i64 j=host(T+1,q,n); n=dat(q,0xc3,SET,setup?8:6); j=host(j+16*gap,q,n); go(j+40*16);
	u8 ack[2]={0x80,0xd2}; int k=hear(j+1,j+18*16,h,&K,&J); *resp=(K-j)/16.0; bool in=setup?rd8(A_setuphere)&&!memcmp(ram+(A_setup-0x20000000),SET,8):rd8(A_bulkout+0x41); return same(h,k,ack,2)&&!conflict&&in; }
// the host's ACK, gap bits after the J at the end of our packet of h_bits bit times
static int h_gap,h_bits; static u8 h_pkt[80]; static int h_len; static i64 h_end; static bool h_done;
static void h_hook(void){ if(tx_first>=0&&!h_done){h_done=true; h_end=host(tx_first+(h_bits-1)*16+16*h_gap,h_pkt,h_len);} }
static bool t_in(int gap,bool adapter,int size,double*resp){ newworld(); u8 d[64]; for(int i=0;i<64;i++)d[i]=rand(); u32 e=adapter?A_bulkin:A_ctlin; put_in(e,d,size,rand()&1); u8 want[80],s[2200]; bool tg=rd8(e+0xa24); int wn=dat(want,tg?0x4b:0xc3,d,size);
	h_bits=enc(s,want,wn); h_gap=gap; h_len=2; h_pkt[0]=0x80;h_pkt[1]=0xd2; h_done=false; hook=h_hook;
	go(T+40+rand()%64); int n=tok(q,0x69,adapter?(2|3<<7):1); i64 j=host(T+1,q,n); go(j+18*16); if(!h_done){*resp=99;return false;} *resp=(tx_first-j)/16.0; go(h_end+30*16); int got=hear(j+1,j+18*16,h,&K,&J);
	return same(h,got,want,wn)&&!conflict&&stat(AC)==1&&rd32m(e+0xa20)==0; }

typedef struct {u8 tok[4];int tn; u8 d[80];int dn; int who; u8 nat[210];int nn; bool ack; u8 want[80];int wn; /* results */ i64 j; bool miss; double resp;} step_t;
static step_t st[64]; static int sn,si,sg; static i64 s0,sdead; static double turnmin=2,turnmax=6.5; static int packets_on_bus;
static void s_hook(void){ if(si>=sn)return; step_t*x=&st[si]; static const u8 A[2]={0x80,0xd2}; static u8 tmp[2300]; static bool wait;
	if(!wait){ if(T<s0-1)return; tx_first=-1; x->j=host(s0,x->tok,x->tn); packets_on_bus++; if(x->dn){x->j=host(x->j+sg*16,x->d,x->dn);packets_on_bus++;} x->miss=false; x->resp=0;
		if(x->who==0){s0=x->j+sg*16;si++;} else if(x->who==2){ i64 e=send(&nseg,x->j+(i64)(16*(turnmin+(turnmax-turnmin)*rand()/RAND_MAX)),x->nat,x->nn); packets_on_bus++; if(x->ack){e=host(e+sg*16,A,2);packets_on_bus++;} s0=e+sg*16;si++; } else {wait=true;sdead=x->j+18*16;} return; }
	if(tx_first>=0){ x->resp=(tx_first-x->j)/16.0; i64 e=tx_first+(enc(tmp,x->want,x->wn)-1)*16; if(x->ack){e=host(e+sg*16,A,2);packets_on_bus++;} s0=e+sg*16; si++; wait=false; }
	else if(T>sdead){ x->miss=true; s0=T+sg*16; si++; wait=false; } }
static step_t*add(u8 pid,int a,int ep,int who){ step_t*x=&st[sn++]; memset(x,0,sizeof*x); x->tn=tok(x->tok,pid,a|ep<<7); x->who=who; x->want[0]=0x80;x->want[1]=0x5a;x->wn=2; return x; }
static void begin(int gap){ newworld(); sn=si=0; sg=gap; packets_on_bus=0; }
static void play_all(void){ s0=T+60+rand()%64; hook=s_hook; i64 z=T; while(si<sn){idle_step(); if(T-z>20000000)stuck("sequence");} go(s0+30*16); }
static int good(double*lo,double*hi){ int g=0; for(int i=0;i<sn;i++)if(st[i].who==1){ int k=st[i].miss?0:hear(st[i].j+1,st[i].j+18*16,h,&K,&J); if(same(h,k,st[i].want,st[i].wn)){g++; if(st[i].resp<*lo)*lo=st[i].resp; if(st[i].resp>*hi)*hi=st[i].resp;} } return g; }
static int ours(void){int n=0;for(int i=0;i<sn;i++)n+=st[i].who==1;return n;}
static void nakstep(void){ add(0x69,2,3,1); }
static int g_ovr=-999; static bool g_conf,g_ovrconf; static int extra_starts;
static int g_starts,g_others;
static void collect(void){  if(ovr_max>g_ovr)g_ovr=ovr_max; g_conf|=conflict; g_ovrconf|=ovrconf; }

static void syms(const char*f){ FILE*z=fopen(f,"r"); char n[50]; u32 a; while(z&&fscanf(z,"%49s %x",n,&a)==2){
#define Y(s,v) if(!strcmp(n,s))v=a;
	Y("handler",A_handler)Y("ack",A_ack)Y("nak",A_nak)Y("stall",A_stall)Y("short_len",A_shortlen)Y("decoder_start",A_start)Y("decoder_clean",A_clean)Y("soft_quick",A_quick)Y("next_is_empty",A_nextempty)Y("tx",A_tx)Y("crc_table",A_crc)Y("crc5_low",A_lo)Y("crc5_high",A_hi)Y("softwire_stats",A_stats)
	Y("address",A_addr)Y("new_address",A_new)Y("control_in",A_ctlin)Y("control_out",A_ctlout)Y("bulk_in",A_bulkin)Y("bulk_out",A_bulkout)Y("setup",A_setup)Y("setup_here",A_setuphere)Y("soft_encode",A_enc) } }
int main(int argc,char**argv){
	if(getenv("LMIN"))Lmin=atoi(getenv("LMIN")); if(getenv("LMAX"))Lmax=atoi(getenv("LMAX")); if(getenv("DL"))DL=atoi(getenv("DL")); printf("\n#### path %d..%d, transmit DMA %d cycles\n",Lmin,Lmax,DL); load_elf(argv[1]); if(argc>2)WS=atoi(argv[2]); if(argc>3)GLITCH=atoi(argv[3]); double ppmmax=argc>4?atof(argv[4]):0; int N=argc>5?atoi(argv[5]):300; srand(1);
	syms("base.sym"); if(argc>6){ char f[100]; sprintf(f,"%s.elf",argv[6]); load_elf(f); sprintf(f,"%s.sym",argv[6]); syms(f); printf("**** %s\n",argv[6]); }
	setup_tables();
	printf("== wait states %d, crossing glitches %d cycles, clock of the host +-%g ppm\n",WS,GLITCH,ppmmax);
#define PP PPM=ppmmax?ppmmax*(2.0*rand()/RAND_MAX-1):0
#define ROW(name,body,post,...) { lo=99;hi=0; printf("%-34s",name); for(int g=2;g<=10;g++){int ok=0,of=0;for(int i=0;i<N;i++){PP; body; collect(); } printf("%5.0f%%",pct(ok,of));} printf(post "\n",##__VA_ARGS__); }
	double r,lo,hi;
	printf("%-34s","gap in bit times"); for(int g=2;g<=10;g++)printf("%6d",g); printf("\n");
	ROW("SETUP -> DATA0, we ACK",bool b=t_out(g,true,&r);of++;ok+=b;if(b){if(r<lo)lo=r;if(r>hi)hi=r;},"  ACK after %.1f..%.1f",lo,hi)
	ROW("OUT adapter -> DATA0, we ACK",bool b=t_out(g,false,&r);of++;ok+=b;if(b){if(r<lo)lo=r;if(r>hi)hi=r;},"  ACK after %.1f..%.1f",lo,hi)
	ROW("our 18 bytes (hub) -> host ACK",bool b=t_in(g,false,18,&r);of++;ok+=b;if(r<lo)lo=r;if(r<99&&r>hi)hi=r;,"  data after %.1f..%.1f",lo,hi)
	ROW("our 64 bytes (adapter) -> host ACK",bool b=t_in(g,true,64,&r);of++;ok+=b;if(r<lo)lo=r;if(r<99&&r>hi)hi=r;,"  data after %.1f..%.1f",lo,hi)
	ROW("our empty packet -> host ACK",bool b=t_in(g,false,0,&r);of++;ok+=b;if(r<lo)lo=r;if(r<99&&r>hi)hi=r;,"  data after %.1f..%.1f",lo,hi)
	double load[11]={0};
	ROW("20 NAK polls back to back",begin(g);for(int k=0;k<20;k++)nakstep();i64 t0=T;play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;load[g]+=100.0*busy/(T-t0)/N;,"  NAK after %.1f..%.1f",lo,hi)
	printf("%-34s","   core 1 busy during these"); for(int g=2;g<=10;g++)printf("%5.0f%%",load[g]); printf("\n");
	ROW("SOF -> IN to us",begin(g);for(int k=0;k<6;k++){step_t*x=add(0xa5,0,0,0);x->tn=tok(x->tok,0xa5,rand());nakstep();}play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;,"")
	ROW("iPod sound 192 bytes -> IN to us",begin(g);for(int k=0;k<3;k++){step_t*x=add(0x69,5,1,2);u8 d[192];for(int i=0;i<192;i++)d[i]=rand();x->nn=dat(x->nat,0xc3,d,192);nakstep();}play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;,"")
	ROW("iPod HID: NAK or 64 bytes+ACK -> IN",begin(g);for(int k=0;k<5;k++){step_t*x=add(0x69,5,2,2);u8 d[64];for(int i=0;i<64;i++)d[i]=rand();if(k&1){x->nn=dat(x->nat,0xc3,d,64);x->ack=true;}else{x->nat[0]=0x80;x->nat[1]=0x5a;x->nn=2;}nakstep();}play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;,"")
	ROW("OUT+DATA to the iPod, its ACK -> IN",begin(g);for(int k=0;k<5;k++){step_t*x=add(0xe1,5,0,2);u8 d[64];for(int i=0;i<64;i++)d[i]=rand();x->dn=dat(x->d,0x4b,d,1+rand()%64);x->nat[0]=0x80;x->nat[1]=0xd2;x->nn=2;nakstep();}play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;,"")
	ROW("DATA+ACK of ours, next IN to us",begin(g);u8 d[64];int n=rand()%65;for(int i=0;i<n;i++)d[i]=rand();put_in(A_bulkin,d,n,rand()&1);step_t*x=add(0x69,2,3,1);x->wn=dat(x->want,rd8(A_bulkin+0xa24)?0x4b:0xc3,d,n);x->ack=true;nakstep();nakstep();play_all();ok+=good(&lo,&hi);of+=ours();g_starts+=starts;g_others+=packets_on_bus;,"")
	printf("override off %d cycles after we let go of the bus at most; starts seen %d for %d packets of others; two senders at once: %s; iPod talks while we override: %s\n",g_ovr,g_starts,g_others,g_conf?"YES":"never",g_ovrconf?"YES":"never");
	// every state of the stuffing counter
	for(int w=0;w<3;w++){ static const char*nm[]={"every SOF number -> IN to us","IN to others, NAKed -> IN to us","DATA of 0-64 random bytes -> IN"}; printf("%-34s",nm[w]); for(int g=2;g<=10;g++){int bad=0,all=0; for(int v=0;v<2048;v+=STEP){ PP; if(w==1&&(v&0x7f)<=2)continue; begin(g); if(w==0){step_t*x=add(0xa5,0,0,0); x->tn=tok(x->tok,0xa5,v);} else if(w==1){step_t*x=add(0x69,0,0,2); x->tn=tok(x->tok,0x69,v); x->nat[0]=0x80;x->nat[1]=0x5a;x->nn=2;} else {step_t*x=add(0x69,5,2,2);u8 d[64];for(int i=0;i<64;i++)d[i]=rand();x->nn=dat(x->nat,v&1?0xc3:0x4b,d,rand()%65);} nakstep(); play_all(); double a=99,b=0; all++; bad+=good(&a,&b)!=1; } printf("%6d",bad); } printf("  not answered of 2048\n"); }
	// interrupt later than usual
	printf("handler entered later by [cycles]: "); for(int e=0;e<=720;e+=60){ int an=0,late=0; double m=0; for(int i=0;i<N;i++){ begin(8); nakstep(); entry_extra=e; s0=T+60+rand()%64; hook=s_hook; while(si<sn)idle_step(); go(T+600); if(!st[0].miss){an++; if(st[0].resp>m)m=st[0].resp;} } printf("%d:%.0f%%(%.1f) ",e,pct(an,N),m); } printf("  answered (latest, bits)\n");
}
