#pragma once

/// 本地图像文件对话框的统一过滤器（本地图区与 MVS 节点面板共用一处字面量）。
/// 中文重复闸按跨文件句子去重，两处各自拼写会被判为新增重复，故集中在此。
inline const char *imageFileDialogFilter()
{
    return "图像文件 (*.bmp *.jpg *.jpeg *.png *.tif *.tiff);;所有文件 (*.*)";
}
