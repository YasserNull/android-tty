"""Inspect AVB structure without changing verification policy or signing data."""
import hashlib
import struct
from pathlib import Path

def cpio_metadata(data):
    offset=0;result={}
    while True:
        if data[offset:offset+6] not in (b'070701',b'070702'):raise ValueError('invalid newc archive')
        f=[int(data[offset+6+i*8:offset+14+i*8],16) for i in range(13)]
        name=data[offset+110:offset+110+f[11]-1].decode();start=(offset+110+f[11]+3)&~3
        if name=='TRAILER!!!':return result
        result[name]=(f[1:6],f[7:11]);offset=(start+f[6]+3)&~3

def avb_metadata(data):
    if data[-64:-60]!=b'AVBf':raise ValueError('AVB footer missing')
    magic,major,minor,size,offset,length=struct.unpack('>4sIIQQQ',data[-64:-28])
    blob=data[offset:offset+length];h=blob[:256]
    if h[:4]!=b'AVB0':raise ValueError('VBMETA missing')
    auth_size,aux_size,algorithm=struct.unpack('>QQI',h[12:32])
    auth=blob[256:256+auth_size];aux=blob[256+auth_size:256+auth_size+aux_size]
    hash_off,hash_size,sig_off,sig_size,key_off,key_size,_,_,desc_off,desc_size=struct.unpack('>10Q',h[32:112])
    flags=struct.unpack('>I',h[120:124])[0]
    key=aux[key_off:key_off+key_size]
    signature_ok=None
    if algorithm==2 and len(key)>=8:
        bits=struct.unpack('>I',key[:4])[0];nbytes=bits//8
        n=int.from_bytes(key[8:8+nbytes],'big')
        signature=int.from_bytes(auth[sig_off:sig_off+sig_size],'big')
        decoded=pow(signature,65537,n).to_bytes(nbytes,'big')
        digest=hashlib.sha256(h+aux).digest()
        payload=bytes.fromhex('3031300d060960864801650304020105000420')+digest
        expected=b'\x00\x01'+b'\xff'*(nbytes-len(payload)-3)+b'\x00'+payload
        signature_ok=decoded==expected and auth[hash_off:hash_off+hash_size]==digest
    descriptors=[];p=desc_off
    while p<desc_off+desc_size:
        tag,following=struct.unpack('>QQ',aux[p:p+16]);desc=aux[p:p+16+following]
        if tag==2:
            image_size,hash_algorithm,name_len,salt_len,digest_len,desc_flags=struct.unpack('>Q32sIIII',desc[16:72])
            name=desc[132:132+name_len].decode();salt=desc[132+name_len:132+name_len+salt_len]
            digest=desc[132+name_len+salt_len:132+name_len+salt_len+digest_len]
            actual=hashlib.new(hash_algorithm.rstrip(b'\0').decode(),salt+data[:image_size]).digest()
            descriptors.append({'partition':name,'image_size':image_size,'flags':desc_flags,'image_digest_matches':digest==actual})
        p+=16+following
    return {'footer_version':[major,minor],'original_image_size':size,'vbmeta_offset':offset,'vbmeta_size':length,
        'algorithm':algorithm,'flags':flags,'rollback_index':int.from_bytes(h[112:120],'big'),
        'rollback_index_location':int.from_bytes(h[124:128],'big'),'public_key_sha256':hashlib.sha256(key).hexdigest(),
        'vbmeta_signature_valid':signature_ok,'hash_descriptors':descriptors,
        'samsung_seandroid':b'SEANDROIDENFORCE' in data,'samsung_signer_v2':b'SignerVer02' in data}

def restore_samsung_trailer(original,output):
    source=original.read_bytes();data=bytearray(output.read_bytes())
    a=avb_metadata(source);b=avb_metadata(data);marker=b'SEANDROIDENFORCE'
    old=source.rindex(marker,0,a['vbmeta_offset']);new=data.rindex(marker,0,b['vbmeta_offset'])
    trailer=source[old:a['original_image_size']];existing=bytes(data[new:b['original_image_size']])
    if existing==trailer:return 0
    if not trailer.startswith(existing):raise ValueError('Samsung trailer prefix changed')
    end=new+len(trailer)
    if end>b['vbmeta_offset'] or any(data[b['original_image_size']:end]):raise ValueError('no zero padding for Samsung trailer restoration')
    data[new:end]=trailer
    data[-52:-44]=struct.pack('>Q',end)
    output.write_bytes(data)
    return len(trailer)-len(existing)
