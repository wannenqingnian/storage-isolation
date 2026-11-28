# Protobuf lite resolves generated message fields by name at runtime.
-keepclassmembers class * extends com.google.protobuf.GeneratedMessageLite {
    <fields>;
}
