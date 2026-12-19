#include <stdio.h>
#include <string.h>
#include "hakios.mt6895_vcp_ioctl.h"
#include "vdec_vectors_hevc_720p_hdr10.h"
static int fails=0, checks=0;
#define CK(x) do{checks++; if(!(x)){printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#x); fails++;}}while(0)
int main(void){
    CK(sizeof(struct hakios_vcp_stream_open_v2)==72u);
    CK(sizeof(struct hakios_vcp_stream_open_ext)==56u);
    CK(hk_vcp_stream_ext_validate_hevc(vdec_hevc_720p_hdr10_au0,sizeof(vdec_hevc_720p_hdr10_au0))==1);
    CK(hk_vcp_stream_ext_validate_hevc(vdec_hevc_720p_hdr10_au1,sizeof(vdec_hevc_720p_hdr10_au1))==0);
    CK(hk_vcp_au_has_param_set(HK_VCP_CODEC_HEVC,vdec_hevc_720p_hdr10_au0,sizeof(vdec_hevc_720p_hdr10_au0))==1);
    CK(hk_vcp_au_has_param_set(HK_VCP_CODEC_HEVC,vdec_hevc_720p_hdr10_au1,sizeof(vdec_hevc_720p_hdr10_au1))==0);
    CK(hk_vcp_stream_ext_validate_hevc(NULL,100)==0);
    CK(hk_vcp_stream_ext_validate_hevc(vdec_hevc_720p_hdr10_au0,8)==0);
    CK(hk_vcp_stream_ext_validate_h264(vdec_hevc_720p_hdr10_au0,sizeof(vdec_hevc_720p_hdr10_au0))==0);
    CK(hk_vcp_stream_ext_validate_hevc((const uint8_t*)"\x00\x00\x00\x01\x40\x01",6)==0);
    if(fails){printf("FAIL: vcp_hevc_abi_test (%d/%d failed)\n",fails,checks);return 1;}
    printf("PASS: vcp_hevc_abi_test (%d checks)\n",checks);return 0;
}
