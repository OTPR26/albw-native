target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i8:8:32-i16:16:32-i64:64-i128:128-v128:64:128-a:0:32-n32:64-S128-Fn32-A271"
target triple = "aarch64-linux-android24"

%0 = type { ptr addrspace(271), i32, i8 }

@head = global { ptr addrspace(271), i32, i8, [3 x i8] } { ptr addrspace(271) null, i32 7, i8 104, [3 x i8] zeroinitializer }, align 4
@table = local_unnamed_addr global [2 x ptr addrspace(271)] zeroinitializer, align 4
@where = external local_unnamed_addr global ptr addrspace(271), align 4
@albw_layout_init_entry = internal constant ptr @albw_layout_init, section "albw_layout_fixups", align 8

; Function Attrs: nounwind
define i32 @walk(ptr addrspace(271) nofree noundef readonly captures(none) %0, i64 noundef %1) local_unnamed_addr #0 {
  %3 = alloca %0, align 4
  %4 = addrspacecast ptr %3 to ptr addrspace(271)
  %5 = addrspacecast ptr addrspace(271) %4 to ptr
  %6 = addrspacecast ptr addrspace(271) %0 to ptr
  call void @llvm.memcpy.p0.p0.i32(ptr align 4 %5, ptr align 4 %6, i32 12, i1 false)
  %7 = trunc i64 %1 to i32
  %8 = inttoptr i32 %7 to ptr addrspace(271)
  %9 = addrspacecast ptr addrspace(271) %4 to ptr
  store ptr addrspace(271) %8, ptr %9, align 4
  %10 = getelementptr inbounds nuw i8, ptr addrspace(271) %4, i32 4
  %11 = addrspacecast ptr addrspace(271) %10 to ptr
  %12 = load i32, ptr %11, align 4
  %13 = addrspacecast ptr addrspace(271) %4 to ptr
  call void @sink(ptr noundef nonnull %13, i32 noundef %12) #3
  %14 = call ptr @llvm.returnaddress.p0(i32 0)
  %15 = addrspacecast ptr %14 to ptr addrspace(271)
  store ptr addrspace(271) %15, ptr @where, align 4
  %16 = addrspacecast ptr addrspace(271) %4 to ptr
  %17 = load ptr addrspace(271), ptr %16, align 4
  %18 = icmp eq ptr addrspace(271) %17, null
  br i1 %18, label %28, label %19

19:                                               ; preds = %2
  %20 = getelementptr inbounds nuw i8, ptr addrspace(271) %17, i32 4
  %21 = addrspacecast ptr addrspace(271) %20 to ptr
  %22 = load i32, ptr %21, align 4
  %23 = getelementptr inbounds nuw i8, ptr addrspace(271) %4, i32 8
  %24 = addrspacecast ptr addrspace(271) %23 to ptr
  %25 = load i8, ptr %24, align 4
  %26 = sext i8 %25 to i32
  %27 = add i32 %22, %26
  br label %28

28:                                               ; preds = %19, %2
  %29 = phi i32 [ %27, %19 ], [ 0, %2 ]
  ret i32 %29
}

declare void @sink(ptr addrspace(271), i32)

define internal void @albw_layout_init() {
entry:
  store ptr addrspace(271) addrspacecast (ptr @head to ptr addrspace(271)), ptr @head, align 1
  store ptr addrspace(271) addrspacecast (ptr @head to ptr addrspace(271)), ptr @table, align 1
  ret void
}

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(none)
declare ptr @llvm.returnaddress.p0(i32 immarg) #1

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p0.p0.i32(ptr noalias writeonly captures(none), ptr noalias readonly captures(none), i32, i1 immarg) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.start.p271(ptr addrspace(271) captures(none)) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.memcpy.p271.p271.i32(ptr addrspace(271) noalias writeonly captures(none), ptr addrspace(271) noalias readonly captures(none), i32, i1 immarg) #2

; Function Attrs: nocallback nofree nosync nounwind willreturn memory(argmem: readwrite)
declare void @llvm.lifetime.end.p271(ptr addrspace(271) captures(none)) #2

attributes #0 = { nounwind "no-trapping-math"="true" "stack-protector-buffer-size"="8" }
attributes #1 = { nocallback nofree nosync nounwind willreturn memory(none) }
attributes #2 = { nocallback nofree nosync nounwind willreturn memory(argmem: readwrite) }
attributes #3 = { nounwind }
