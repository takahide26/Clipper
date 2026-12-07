#include <jni.h>
#include <whisper.h>
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <algorithm>
#include <cmath>
struct Observer { JavaVM* vm; jobject obj; jmethodID progress; jmethodID cancel; int64_t duration_ms; };
static std::mutex model_mutex;
static whisper_context* cached=nullptr;
static std::string cached_path;
extern "C" JNIEXPORT jobjectArray JNICALL Java_com_takahide26_clipper_MainActivity_nativeCaption(JNIEnv* env,jclass,jstring model,jbyteArray pcm,jstring language,jint quality,jobject observer){
const char* path=env->GetStringUTFChars(model,nullptr);auto cp=whisper_context_default_params();cp.use_gpu=false;std::lock_guard<std::mutex> guard(model_mutex);if(!cached||cached_path!=path){if(cached)whisper_free(cached);cached=whisper_init_from_file_with_params(path,cp);cached_path=path;}auto* ctx=cached;env->ReleaseStringUTFChars(model,path);if(!ctx)return nullptr;
jsize n=env->GetArrayLength(pcm);std::vector<jbyte> bytes(n);env->GetByteArrayRegion(pcm,0,n,bytes.data());std::vector<float> samples(n/2);for(int i=0;i<n/2;i++){unsigned v=(unsigned char)bytes[2*i]|((unsigned)(unsigned char)bytes[2*i+1]<<8);samples[i]=(v>=32768?int(v)-65536:int(v))/32768.f;}
const char* lang=env->GetStringUTFChars(language,nullptr);auto p=whisper_full_default_params(quality!=2?WHISPER_SAMPLING_GREEDY:WHISPER_SAMPLING_BEAM_SEARCH);p.language=lang;p.n_threads=std::max(1u,std::min(6u,std::thread::hardware_concurrency()));p.greedy.best_of=1;p.beam_search.beam_size=quality==2?5:2;p.token_timestamps=quality!=0; if(quality!=2){p.temperature_inc=0.0f;}
 jclass oc=env->GetObjectClass(observer);JavaVM* vm=nullptr;env->GetJavaVM(&vm);Observer o{vm,env->NewGlobalRef(observer),env->GetMethodID(oc,"progress","(I)V"),env->GetMethodID(oc,"cancelled","()Z"),static_cast<int64_t>(samples.size()/16)};env->DeleteLocalRef(oc);
 p.progress_callback=[](whisper_context*,whisper_state*,int progress,void* data){auto* o=static_cast<Observer*>(data);JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return;e->CallVoidMethod(o->obj,o->progress,(jint)progress);if(attach)o->vm->DetachCurrentThread();};p.progress_callback_user_data=&o;
 p.new_segment_callback=[](whisper_context* ctx,whisper_state*,int,void* data){auto* o=static_cast<Observer*>(data);int n=whisper_full_n_segments(ctx);if(n<=0||o->duration_ms<=0)return;int pct=static_cast<int>(std::min<int64_t>(99,whisper_full_get_segment_t1(ctx,n-1)*1000/o->duration_ms));JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return;e->CallVoidMethod(o->obj,o->progress,(jint)pct);if(attach)o->vm->DetachCurrentThread();};p.new_segment_callback_user_data=&o;
 p.abort_callback=[](void* data)->bool{auto* o=static_cast<Observer*>(data);JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return true;bool stop=e->CallBooleanMethod(o->obj,o->cancel)==JNI_TRUE;if(attach)o->vm->DetachCurrentThread();return stop;};p.abort_callback_user_data=&o;
 // Whisper audio context is measured in 20 ms encoder frames. Short clips
 // need not encode a full 30-second window. Keep a 2-second margin.
 if(quality!=2 && samples.size()<28*16000){
   int frames=static_cast<int>((samples.size()+319)/320)+100;
   p.audio_ctx=std::min(1500,std::max(256,((frames+63)/64)*64));
 }
 if(quality==0){p.max_len=0;p.split_on_word=false;}
 p.no_context=true;p.no_speech_thold=0.6f;if(quality!=0){p.max_len=48;p.split_on_word=true;}p.translate=false;p.print_progress=false;p.print_realtime=false;p.print_timestamps=false;int rc=whisper_full(ctx,p,samples.data(),samples.size());
 if(rc && p.audio_ctx>0 && !p.abort_callback(p.abort_callback_user_data)){
   p.audio_ctx=0;rc=whisper_full(ctx,p,samples.data(),samples.size());
 }env->ReleaseStringUTFChars(language,lang);env->DeleteGlobalRef(o.obj);if(rc){return nullptr;}int count=whisper_full_n_segments(ctx);jclass cls=env->FindClass("java/lang/String");auto result=env->NewObjectArray(count*3,cls,nullptr);for(int i=0;i<count;i++){std::string vals[]={std::to_string(whisper_full_get_segment_t0(ctx,i)*10),std::to_string(whisper_full_get_segment_t1(ctx,i)*10),whisper_full_get_segment_text(ctx,i)};for(int j=0;j<3;j++){jstring value=env->NewStringUTF(vals[j].c_str());env->SetObjectArrayElement(result,i*3+j,value);env->DeleteLocalRef(value);}}return result;}
